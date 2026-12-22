#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

/*
 * game_sim.c -- Game simulation for Signal Space Miner.
 * Used by both the authoritative server and the client (local sim).
 * All rendering, audio, and sokol references are excluded.
 * Global state replaced with world_t *w and server_player_t *sp parameters.
 *
 * ⚠️  DO NOT MECHANICALLY SPLIT THIS FILE.  ⚠️
 *
 * Yes, this file is large (~14.5k LOC as of 2026-07 — it has roughly
 * tripled since this banner was written at ~5k LOC, so re-validate the
 * blocking rationale below before citing it). The split is tracked as
 * #272 slices 2-6. Those slices are intentionally BLOCKED on the engine
 * refactor in #285 (streaming entity pool + persistent station catalog).
 * Splitting along the current data shape would lock in
 * `MAX_STATIONS=8`-style assumptions across six new files; every one of
 * them would need to be re-touched when #285 lands. The only
 * universally-correct slice was slice 1 (save/load → server/sim_save.c,
 * commit 8611749), which doesn't depend on the data shape. Slices that
 * provably don't touch `MAX_*` constants, `WORLD_RADIUS`, or the spatial
 * grid may be extracted on the same evidence standard as slice 1 —
 * document that evidence in the commit message. Until #285 Phase 3
 * lands, keep edits in this file behind banner comments and resist the
 * urge to extract anything else.
 *
 * If you're reading this because the file is unwieldy: feature work that
 * touches `MAX_*` constants, `WORLD_RADIUS`, or the spatial grid IS a
 * slice of #285 in disguise — file it against #285, not as a refactor.
 */
#include "game_sim.h"
#include "broken_corridor.h"
#include "tractor.h"
#include "laser.h"
#include "cargo_legality.h"
#include "faction.h"
#include "manifest.h"
#include "contract_fit.h"
#include "station_policy.h"
#include "gossip.h"
#include "ship.h"
#include "sim_scent.h"
#include "sim_ai.h"
#include "sim_autopilot.h"
#include "signal_intelligence.h"
#include "sim_nav.h"
#include "sim_asteroid.h"
#include "sim_physics.h"
#include "sim_ship.h"
#include "sim_production.h"
#include "sim_construction.h"
#include "sim_mining.h"
#include "signal_model.h"
#include "cargo_receipt_issue.h"
#include "cargo_receipt_trust.h"
#include "handoff_flow.h"
#include "mining.h"
#include "pubkey_proof.h"
#include "rng.h"
#include "sha256.h"   /* signal_chain_hash_block */
#include "signal_crypto.h" /* Ed25519 verify for signed actions (#479 A.3) */
#include "signal_memzero.h"
#include "station_authority.h"
#include "actor_principal_resolver.h"
#include "public_actor_resolver.h"
#include "contract_ownership.h"
#include "ship_birth_reservation.h"
#include "net_protocol.h"
#if defined(SIGNAL_SERVER_PERSISTENCE)
#include "persistence_io.h"
#endif

#include "chain_log.h"         /* per-station signed event log (#479 C) */
#include "protocol.h"      /* NET_MSG_SIGNED_ACTION + signed_action_type_t */
#include "wire_codec.h"
#include <math.h>
#include <limits.h>
#include <float.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef SIM_PROFILE
#include <time.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#endif
#ifdef _WIN32
#include <direct.h>   /* _mkdir */
#else
#include <dirent.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define SIGNAL_MAYBE_UNUSED __attribute__((unused))
#else
#define SIGNAL_MAYBE_UNUSED
#endif

/* SIM_LOG moved to game_sim.h so all sim_*.c files share the same macro. */

/* --- Station-local ledger economy ---
 * All credits are per-station. There is no global wallet.
 * Players earn by smelting/delivering at a station and spend at that station.
 * Cross-station wealth transfer requires physically hauling goods. */

/* Forward decl — definition below. The declaration in game_sim.h
 * makes this externally visible; the forward decl here is just so
 * the early helper code in this file can call it. */

/* Token-based ledger compatibility shim.
 *
 * #257 / #479-A.1 keys ledger entries by Ed25519 pubkey (32B). Pre-A.1
 * callers and pre-A.4 saves used 8B session tokens; some legacy paths
 * (NPC players, dev-mode anonymous play) still don't have a registered
 * pubkey at the call site. Rather than duplicate every helper, the
 * token-based functions construct a "pseudo-pubkey" by placing the
 * 8B token in the first 8 bytes of a 32B buffer and zero-filling the
 * rest. Real Layer-A.1 pubkeys are full Ed25519 public keys with
 * statistically zero chance of having 24 trailing zero bytes, so
 * pseudo-pubkeys and real pubkeys never collide. */
static void token_to_pseudo_pubkey(const uint8_t *token, uint8_t pseudo[32]) {
    memset(pseudo, 0, 32);
    if (token) memcpy(pseudo, token, 8);
}

void ledger_pubkey_from_token(const uint8_t token[8], uint8_t out[32]) {
    if (!out) return;
    token_to_pseudo_pubkey(token, out);
}

static bool secure_bytes_nonzero(const uint8_t *bytes, size_t len);
static bool pubkey_is_zero(const uint8_t pk[32]);
static bool bytes_any(const uint8_t *bytes, size_t len);

static float ledger_sanitize_float(float value) {
    if (!isfinite(value)) return 0.0f;
    if (value > LEDGER_FLOAT_LIMIT) return LEDGER_FLOAT_LIMIT;
    if (value < -LEDGER_FLOAT_LIMIT) return -LEDGER_FLOAT_LIMIT;
    return value;
}

static void ledger_add_stat_u32(uint32_t *field, float amount) {
    if (!field || !isfinite(amount) || amount <= 0.0f) return;
    float room = (float)(UINT32_MAX - *field);
    if (amount >= room) {
        *field = UINT32_MAX;
    } else {
        *field += (uint32_t)amount;
    }
}

void ledger_sanitize_station(station_t *st) {
    if (!st) return;
    if (st->ledger_count < 0) st->ledger_count = 0;
    if (st->ledger_count > STATION_LEDGER_MAX) st->ledger_count = STATION_LEDGER_MAX;
    for (int i = 0; i < st->ledger_count; i++) {
        st->ledger[i].balance = ledger_sanitize_float(st->ledger[i].balance);
        st->ledger[i].lifetime_supply = ledger_sanitize_float(st->ledger[i].lifetime_supply);
    }
}

float ledger_balance(const station_t *st, const uint8_t *token) {
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(token, pseudo);
    return ledger_balance_by_pubkey(st, pseudo);
}

/* Net currency this station has issued, derived from the ledger
 * (single source of truth). Equal to -Σ(balance) over all entries.
 * A positive value means the station has more in player accounts
 * than has been redeemed — i.e. it's in net debt to its players.
 *
 * Was previously a stored `station_t::credit_pool` field with its
 * own +=/-= mutations paired with ledger writes. The field is gone;
 * conservation is structural now. */
float station_credit_pool(const station_t *st) {
    float total = 0.0f;
    int count = st->ledger_count;
    if (count < 0) count = 0;
    if (count > STATION_LEDGER_MAX) count = STATION_LEDGER_MAX;
    for (int i = 0; i < count; i++) {
        total = ledger_sanitize_float(total + ledger_sanitize_float(st->ledger[i].balance));
    }
    return ledger_sanitize_float(-total);
}

void ledger_earn(station_t *st, const uint8_t *token, float amount) {
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(token, pseudo);
    ledger_earn_by_pubkey(st, pseudo, amount);
}

bool ledger_spend(station_t *st, const uint8_t *token, float amount, ship_t *ship) {
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(token, pseudo);
    return ledger_spend_by_pubkey(st, pseudo, amount, ship);
}

/* Force a debit through even when the balance can't cover it. The
 * shortfall pushes the ledger into negative — the player owes the
 * station. Use for unrefusable services (spawn fee, mandatory repair)
 * where rejecting the spend would leave the ship in a worse state. */
void ledger_force_debit(station_t *st, const uint8_t *token, float amount, ship_t *ship) {
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(token, pseudo);
    ledger_force_debit_by_pubkey(st, pseudo, amount, ship);
}

/* Full-price transfer from station to player ledger — used for
 * inter-station contract deliveries (no smelt cut, unlike
 * ledger_credit_supply). The credit appears on the player's ledger;
 * the station's derived pool decreases by the same amount. Caller is
 * responsible for contract bookkeeping. */
void ledger_earn_from_pool(station_t *st, const uint8_t *token, float amount) {
    /* Same shape as ledger_earn — full credit, no station cut. */
    ledger_earn(st, token, amount);
}

/* ---- PubKey-based ledger API (#257 #479) ---- */
/* New ledger functions that use player pubkey (32B) instead of session
 * token (8B). Relationships survive token rotation. */

float ledger_balance_by_pubkey(const station_t *st, const uint8_t pubkey[32]) {
    if (!pubkey) return 0.0f;
    int count = st->ledger_count;
    if (count < 0) count = 0;
    if (count > STATION_LEDGER_MAX) count = STATION_LEDGER_MAX;
    for (int i = 0; i < count; i++)
        if (memcmp(st->ledger[i].player_pubkey, pubkey, 32) == 0)
            return ledger_sanitize_float(st->ledger[i].balance);
    return 0.0f;
}

void ledger_earn_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount) {
    if (!isfinite(amount) || amount <= 0.0f) return;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return;
    st->ledger[idx].balance = ledger_sanitize_float(st->ledger[idx].balance + amount);
    ledger_add_stat_u32(&st->ledger[idx].lifetime_credits_in, amount);
}

typedef struct {
    bool ready;
    int index;
    int ledger_count;
    station_ledger_entry_t row;
} ledger_earn_stage_t;

/*
 * Prepare one exact ledger credit without mutating the station. Transactional
 * cargo callers use this before a durable chain append, then apply the bounded
 * row/count copy only after the append succeeds.
 */
static bool ledger_stage_earn_by_pubkey(
    const station_t *st, const uint8_t pubkey[32],
    float amount, ledger_earn_stage_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!st || !pubkey || !out ||
        !isfinite(amount) || amount <= 0.0f ||
        st->ledger_count < 0 ||
        st->ledger_count > STATION_LEDGER_MAX) {
        return false;
    }
    bool nonzero = false;
    for (size_t i = 0; i < 32; i++) {
        if (pubkey[i] != 0) {
            nonzero = true;
            break;
        }
    }
    if (!nonzero) return false;

    int index = -1;
    int count_after = st->ledger_count;
    station_ledger_entry_t row = {0};
    for (int i = 0; i < st->ledger_count; i++) {
        if (memcmp(st->ledger[i].player_pubkey,
                   pubkey, 32) == 0) {
            index = i;
            row = st->ledger[i];
            break;
        }
    }
    if (index < 0 && st->ledger_count < STATION_LEDGER_MAX) {
        index = st->ledger_count;
        count_after++;
        memcpy(row.player_pubkey, pubkey,
               sizeof(row.player_pubkey));
    } else if (index < 0) {
        float worst = 0.0f;
        for (int i = 0; i < STATION_LEDGER_MAX; i++) {
            if (st->ledger[i].balance > 0.01f)
                continue;
            if (index < 0 ||
                st->ledger[i].lifetime_supply < worst) {
                index = i;
                worst = st->ledger[i].lifetime_supply;
            }
        }
        if (index < 0) return false;
        memcpy(row.player_pubkey, pubkey,
               sizeof(row.player_pubkey));
    }

    float before = ledger_sanitize_float(row.balance);
    float after =
        ledger_sanitize_float(before + amount);
    if (!isfinite(after) ||
        fabsf((after - before) - amount) > 0.001f) {
        return false;
    }
    row.balance = after;
    ledger_add_stat_u32(
        &row.lifetime_credits_in, amount);
    *out = (ledger_earn_stage_t){
        .ready = true,
        .index = index,
        .ledger_count = count_after,
        .row = row,
    };
    return true;
}

static uint32_t ledger_saturating_u32_sum(uint32_t a, uint32_t b) {
    return UINT32_MAX - a < b ? UINT32_MAX : a + b;
}

static bool ledger_stage_pod_sale_by_pubkey(
    const station_t *st, const uint8_t pubkey[32],
    float amount, uint32_t units, uint8_t commodity,
    ledger_earn_stage_t *out) {
    if (!ledger_stage_earn_by_pubkey(
            st, pubkey, amount, out)) {
        return false;
    }
    out->row.lifetime_ore_units =
        ledger_saturating_u32_sum(
            out->row.lifetime_ore_units, units);
    out->row.top_commodity = commodity;
    return true;
}

static bool ledger_stage_supply_credit_by_pubkey(
    const station_t *st, const uint8_t pubkey[32], float ore_value,
    uint32_t ore_units, uint8_t commodity,
    ledger_earn_stage_t *out, float *out_credited) {
    if (out_credited) *out_credited = 0.0f;
    if (!isfinite(ore_value) || ore_value <= 0.0f ||
        !out || !out_credited) {
        return false;
    }
    float credited = ore_value * 0.65f;
    if (!isfinite(credited) || credited < 0.01f ||
        !ledger_stage_earn_by_pubkey(st, pubkey, credited, out)) {
        return false;
    }
    float lifetime_before = ledger_sanitize_float(out->row.lifetime_supply);
    float lifetime_after = ledger_sanitize_float(lifetime_before + ore_value);
    if (!isfinite(lifetime_after) ||
        fabsf((lifetime_after - lifetime_before) - ore_value) > 0.001f) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->row.lifetime_supply = lifetime_after;
    if (ore_units > 0) {
        out->row.lifetime_ore_units = ledger_saturating_u32_sum(
            out->row.lifetime_ore_units, ore_units);
        out->row.top_commodity = commodity;
    }
    *out_credited = credited;
    return true;
}

static bool server_player_ledger_identity(const server_player_t *sp,
                                          uint8_t out[32]) {
    if (!sp || !out) return false;
    if (server_player_copy_verified_pubkey(sp, out)) return true;
    ledger_pubkey_from_token(sp->session_token, out);
    return bytes_any(out, 32);
}

/* ---- Durable payout idempotence (#686) --------------------------- */

enum {
    STATION_PAYOUT_JOURNAL_INITIAL_CAPACITY = 64,
};

static bool bytes_any(const uint8_t *bytes, size_t len) {
    if (!bytes) return false;
    uint8_t any = 0;
    for (size_t i = 0; i < len; i++) any |= bytes[i];
    return any != 0;
}

static SIGNAL_MAYBE_UNUSED const char *station_payout_action_name(
    station_payout_action_t action) {
    switch (action) {
    case STATION_PAYOUT_POD_INTAKE: return "pod-intake";
    case STATION_PAYOUT_CONTRACT_CARGO: return "contract-cargo";
    case STATION_PAYOUT_CONTRACT_FRAGMENT: return "contract-fragment";
    case STATION_PAYOUT_BOUND_FREIGHT: return "bound-freight";
    case STATION_PAYOUT_BOUND_FREIGHT_ORIGIN:
        return "bound-freight-origin";
    case STATION_PAYOUT_BLACK_MARKET: return "black-market";
    case STATION_PAYOUT_SMELT_TOWER: return "smelt-tower";
    case STATION_PAYOUT_SMELT_FRACTURER: return "smelt-fracturer";
    case STATION_PAYOUT_BUILD_DELIVERY: return "build-delivery";
    default: return "invalid";
    }
}

bool station_payout_identity(const station_t *station,
                             station_payout_action_t action,
                             const uint8_t source_identity[32],
                             uint8_t out[32]) {
    static const uint8_t domain[] = "signal/station-payout/v1";
    if (out) memset(out, 0, 32);
    if (!station || !out || !source_identity ||
        action <= STATION_PAYOUT_NONE || action >= STATION_PAYOUT_COUNT ||
        station->id == 0 ||
        !bytes_any(station->station_actor_id,
                   sizeof(station->station_actor_id)) ||
        !bytes_any(station->station_pubkey,
                   sizeof(station->station_pubkey)) ||
        !bytes_any(source_identity, 32)) {
        return false;
    }

    uint8_t header[6] = {0};
    wire_write_u32_le(header, station->id);
    header[4] = (uint8_t)action;
    header[5] = station->authority_registry_version;
    sha256_ctx_t hash;
    sha256_init(&hash);
    sha256_update(&hash, domain, sizeof(domain) - 1u);
    sha256_update(&hash, header, sizeof(header));
    sha256_update(&hash, station->station_actor_id,
                  sizeof(station->station_actor_id));
    sha256_update(&hash, station->station_pubkey,
                  sizeof(station->station_pubkey));
    sha256_update(&hash, source_identity, 32);
    sha256_final(&hash, out);
    return true;
}

const station_payout_receipt_t *station_payout_find(
    const world_t *w, const uint8_t payout_id[32]) {
    if (!w || !payout_id ||
        w->payout_journal.count > w->payout_journal.capacity ||
        (w->payout_journal.count > 0 && !w->payout_journal.entries)) {
        return NULL;
    }
    for (uint32_t i = 0; i < w->payout_journal.count; i++) {
        if (memcmp(w->payout_journal.entries[i].payout_id,
                   payout_id, 32) == 0) {
            return &w->payout_journal.entries[i];
        }
    }
    return NULL;
}

static bool station_payout_journal_reserve(world_t *w, uint32_t needed) {
    if (!w || needed > STATION_PAYOUT_JOURNAL_MAX_ENTRIES ||
        w->payout_journal.count > w->payout_journal.capacity ||
        (w->payout_journal.count > 0 && !w->payout_journal.entries)) {
        return false;
    }
    if (needed <= w->payout_journal.capacity) return true;
    uint32_t capacity = w->payout_journal.capacity;
    if (capacity == 0) capacity = STATION_PAYOUT_JOURNAL_INITIAL_CAPACITY;
    while (capacity < needed) {
        if (capacity > STATION_PAYOUT_JOURNAL_MAX_ENTRIES / 2u) {
            capacity = STATION_PAYOUT_JOURNAL_MAX_ENTRIES;
            break;
        }
        capacity *= 2u;
    }
    /* The hard journal cap keeps the allocation below SIZE_MAX even on
     * 32-bit targets, so no second multiplication-overflow guard is needed. */
    if (capacity < needed) {
        return false;
    }
    station_payout_receipt_t *entries = realloc(
        w->payout_journal.entries,
        (size_t)capacity * sizeof(*entries));
    if (!entries) return false;
    if (capacity > w->payout_journal.capacity) {
        memset(entries + w->payout_journal.capacity, 0,
               (size_t)(capacity - w->payout_journal.capacity) *
                   sizeof(*entries));
    }
    w->payout_journal.entries = entries;
    w->payout_journal.capacity = capacity;
    return true;
}

station_payout_prepare_status_t station_payout_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    const uint8_t source_identity[32], const uint8_t recipient_pubkey[32],
    float amount, station_payout_stage_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!w || !out || station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx]) ||
        !recipient_pubkey || !bytes_any(recipient_pubkey, 32) ||
        !isfinite(amount) || amount <= 0.0f || amount > LEDGER_FLOAT_LIMIT) {
        return STATION_PAYOUT_PREPARE_INVALID;
    }
    station_payout_receipt_t receipt = {0};
    if (!station_payout_identity(&w->stations[station_idx], action,
                                 source_identity, receipt.payout_id)) {
        return STATION_PAYOUT_PREPARE_INVALID;
    }
    const station_payout_receipt_t *duplicate =
        station_payout_find(w, receipt.payout_id);
    if (duplicate) {
        out->status = STATION_PAYOUT_PREPARE_DUPLICATE;
        out->receipt = *duplicate;
        SIM_LOG("[payout] replay %02x%02x%02x%02x action=%s amount=%.2f\n",
                duplicate->payout_id[0], duplicate->payout_id[1],
                duplicate->payout_id[2], duplicate->payout_id[3],
                station_payout_action_name(action), duplicate->amount);
        return out->status;
    }
    if (w->payout_journal.count == UINT32_MAX ||
        !station_payout_journal_reserve(
            w, w->payout_journal.count + 1u)) {
        out->status = STATION_PAYOUT_PREPARE_NO_MEMORY;
        return out->status;
    }
    static const uint8_t recipient_domain[] =
        "signal/station-payout-recipient/v1";
    sha256_ctx_t recipient_hash;
    sha256_init(&recipient_hash);
    sha256_update(&recipient_hash, recipient_domain,
                  sizeof(recipient_domain) - 1u);
    sha256_update(&recipient_hash, recipient_pubkey, 32);
    sha256_final(&recipient_hash, receipt.recipient_hash);
    receipt.station_id = w->stations[station_idx].id;
    receipt.committed_tick = w->tick;
    receipt.amount = amount;
    receipt.action = (uint8_t)action;
    receipt.authority_generation =
        w->stations[station_idx].authority_registry_version;
    out->status = STATION_PAYOUT_PREPARE_READY;
    out->receipt = receipt;
    return out->status;
}

bool station_payout_commit(world_t *w,
                           const station_payout_stage_t *stage) {
    if (!w || !stage || stage->status != STATION_PAYOUT_PREPARE_READY ||
        w->payout_journal.count >= w->payout_journal.capacity ||
        !w->payout_journal.entries ||
        station_payout_find(w, stage->receipt.payout_id)) {
        return false;
    }
    w->payout_journal.entries[w->payout_journal.count++] = stage->receipt;
    SIM_LOG("[payout] commit %02x%02x%02x%02x action=%s amount=%.2f\n",
            stage->receipt.payout_id[0], stage->receipt.payout_id[1],
            stage->receipt.payout_id[2], stage->receipt.payout_id[3],
            station_payout_action_name(
                (station_payout_action_t)stage->receipt.action),
            stage->receipt.amount);
    return true;
}

bool station_payout_credit_batch_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    uint8_t (*source_identities)[32], const float *amounts,
    uint16_t count, const uint8_t recipient_pubkey[32],
    station_payout_credit_batch_stage_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!w || !out || !source_identities || !amounts ||
        !recipient_pubkey || count == 0 ||
        count > STATION_PAYOUT_BATCH_MAX ||
        station_idx < 0 || station_idx >= MAX_STATIONS ||
        (uint32_t)count > UINT32_MAX - w->payout_journal.count ||
        !station_payout_journal_reserve(
            w, w->payout_journal.count + (uint32_t)count)) {
        return false;
    }
    float total = 0.0f;
    for (uint16_t i = 0; i < count; i++) {
        if (!isfinite(amounts[i]) || amounts[i] <= 0.0f ||
            total > LEDGER_FLOAT_LIMIT - amounts[i]) {
            return false;
        }
        if (station_payout_prepare(
                w, station_idx, action, source_identities[i],
                recipient_pubkey, amounts[i],
                &out->payout_stages[i]) !=
                STATION_PAYOUT_PREPARE_READY) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        for (uint16_t prior = 0; prior < i; prior++) {
            if (memcmp(
                    out->payout_stages[prior].receipt.payout_id,
                    out->payout_stages[i].receipt.payout_id, 32) == 0) {
                memset(out, 0, sizeof(*out));
                return false;
            }
        }
        total += amounts[i];
    }
    ledger_earn_stage_t ledger = {0};
    if (!ledger_stage_earn_by_pubkey(
            &w->stations[station_idx], recipient_pubkey,
            total, &ledger)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->ready = true;
    out->ledger_index = ledger.index;
    out->ledger_count = ledger.ledger_count;
    out->ledger_row = ledger.row;
    out->payout_count = count;
    out->total_amount = total;
    return true;
}

bool station_payout_credit_batch_commit(
    world_t *w, station_t *station, ship_t *recipient_ship,
    const station_payout_credit_batch_stage_t *stage) {
    if (!w || !station || !stage || !stage->ready ||
        stage->payout_count == 0 ||
        stage->payout_count > STATION_PAYOUT_BATCH_MAX ||
        stage->ledger_index < 0 ||
        stage->ledger_index >= STATION_LEDGER_MAX ||
        stage->ledger_count < 0 ||
        stage->ledger_count > STATION_LEDGER_MAX) {
        return false;
    }
    for (uint16_t i = 0; i < stage->payout_count; i++) {
        if (!station_payout_commit(w, &stage->payout_stages[i]))
            return false;
    }
    station->ledger[stage->ledger_index] = stage->ledger_row;
    station->ledger_count = stage->ledger_count;
    if (recipient_ship)
        recipient_ship->stat_credits_earned += stage->total_amount;
    return true;
}

bool station_payout_supply_prepare(
    world_t *w, int station_idx, station_payout_action_t action,
    const uint8_t source_identity[32], const uint8_t recipient_pubkey[32],
    float supply_value, const station_payout_supply_stage_t *prior,
    station_payout_supply_stage_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!w || !out || station_idx < 0 || station_idx >= MAX_STATIONS)
        return false;
    const station_t *ledger_source = &w->stations[station_idx];
    station_t staged_station = {0};
    if (prior) {
        if (!prior->ready || prior->ledger_index < 0 ||
            prior->ledger_index >= STATION_LEDGER_MAX ||
            prior->ledger_count < 0 ||
            prior->ledger_count > STATION_LEDGER_MAX) {
            return false;
        }
        staged_station.ledger_count = ledger_source->ledger_count;
        memcpy(staged_station.ledger, ledger_source->ledger,
               sizeof(staged_station.ledger));
        staged_station.ledger[prior->ledger_index] = prior->ledger_row;
        staged_station.ledger_count = prior->ledger_count;
        ledger_source = &staged_station;
    }
    ledger_earn_stage_t ledger = {0};
    float credited = 0.0f;
    if (!ledger_stage_supply_credit_by_pubkey(
            ledger_source, recipient_pubkey,
            supply_value, 0, 0, &ledger, &credited) ||
        station_payout_prepare(
            w, station_idx, action, source_identity,
            recipient_pubkey, credited,
            &out->payout_stage) != STATION_PAYOUT_PREPARE_READY) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->ready = true;
    out->ledger_index = ledger.index;
    out->ledger_count = ledger.ledger_count;
    out->ledger_row = ledger.row;
    out->credited_amount = credited;
    return true;
}

bool station_payout_supply_commit(
    world_t *w, station_t *station, ship_t *recipient_ship,
    const station_payout_supply_stage_t *stage) {
    if (!w || !station || !stage || !stage->ready ||
        stage->ledger_index < 0 ||
        stage->ledger_index >= STATION_LEDGER_MAX ||
        stage->ledger_count < 0 ||
        stage->ledger_count > STATION_LEDGER_MAX ||
        !station_payout_commit(w, &stage->payout_stage)) {
        return false;
    }
    station->ledger[stage->ledger_index] = stage->ledger_row;
    station->ledger_count = stage->ledger_count;
    if (recipient_ship)
        recipient_ship->stat_credits_earned += stage->credited_amount;
    return true;
}

bool world_migrate_legacy_ledger_to_pubkey(
    world_t *w,
    const uint8_t session_token[8],
    const uint8_t pubkey[32]) {
    if (!w || !session_token || !pubkey ||
        !secure_bytes_nonzero(session_token, 8) ||
        pubkey_is_zero(pubkey)) {
        return false;
    }
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(session_token, pseudo);
    if (memcmp(pseudo, pubkey, sizeof(pseudo)) == 0) return true;

    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        ledger_sanitize_station(st);
        int legacy_idx = -1;
        int pubkey_idx = -1;
        for (int i = 0; i < st->ledger_count; i++) {
            if (memcmp(st->ledger[i].player_pubkey,
                       pseudo, sizeof(pseudo)) == 0) {
                legacy_idx = i;
            }
            if (memcmp(st->ledger[i].player_pubkey,
                       pubkey, 32) == 0) {
                pubkey_idx = i;
            }
        }
        if (legacy_idx < 0) continue;
        if (pubkey_idx < 0) {
            memcpy(st->ledger[legacy_idx].player_pubkey, pubkey, 32);
            continue;
        }

        float legacy_balance = st->ledger[legacy_idx].balance;
        float legacy_supply = st->ledger[legacy_idx].lifetime_supply;
        uint32_t legacy_ore_units =
            st->ledger[legacy_idx].lifetime_ore_units;
        uint8_t legacy_top_commodity =
            st->ledger[legacy_idx].top_commodity;
        uint64_t legacy_first_dock =
            st->ledger[legacy_idx].first_dock_tick;
        uint64_t legacy_last_dock =
            st->ledger[legacy_idx].last_dock_tick;
        uint32_t legacy_total_docks =
            st->ledger[legacy_idx].total_docks;
        uint32_t pubkey_total_docks =
            st->ledger[pubkey_idx].total_docks;
        uint32_t legacy_credits_in =
            st->ledger[legacy_idx].lifetime_credits_in;
        uint32_t legacy_credits_out =
            st->ledger[legacy_idx].lifetime_credits_out;

        st->ledger[pubkey_idx].balance = ledger_sanitize_float(
            st->ledger[pubkey_idx].balance + legacy_balance);
        st->ledger[pubkey_idx].lifetime_supply = ledger_sanitize_float(
            st->ledger[pubkey_idx].lifetime_supply + legacy_supply);
        if (legacy_total_docks > 0 &&
            (pubkey_total_docks == 0 ||
             legacy_first_dock <
                 st->ledger[pubkey_idx].first_dock_tick)) {
            st->ledger[pubkey_idx].first_dock_tick =
                legacy_first_dock;
        }
        if (legacy_last_dock >
            st->ledger[pubkey_idx].last_dock_tick) {
            st->ledger[pubkey_idx].last_dock_tick =
                legacy_last_dock;
        }
        st->ledger[pubkey_idx].total_docks =
            ledger_saturating_u32_sum(
                st->ledger[pubkey_idx].total_docks,
                legacy_total_docks);
        if (legacy_ore_units >
            st->ledger[pubkey_idx].lifetime_ore_units) {
            st->ledger[pubkey_idx].top_commodity =
                legacy_top_commodity;
        }
        st->ledger[pubkey_idx].lifetime_ore_units =
            ledger_saturating_u32_sum(
                st->ledger[pubkey_idx].lifetime_ore_units,
                legacy_ore_units);
        st->ledger[pubkey_idx].lifetime_credits_in =
            ledger_saturating_u32_sum(
                st->ledger[pubkey_idx].lifetime_credits_in,
                legacy_credits_in);
        st->ledger[pubkey_idx].lifetime_credits_out =
            ledger_saturating_u32_sum(
                st->ledger[pubkey_idx].lifetime_credits_out,
                legacy_credits_out);

        if (legacy_idx < st->ledger_count - 1) {
            memmove(&st->ledger[legacy_idx],
                    &st->ledger[legacy_idx + 1],
                    (size_t)(st->ledger_count - legacy_idx - 1) *
                        sizeof(st->ledger[0]));
        }
        st->ledger_count--;
        memset(&st->ledger[st->ledger_count], 0,
               sizeof(st->ledger[0]));
    }
    return true;
}

bool ledger_spend_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount, ship_t *ship) {
    if (!isfinite(amount)) return false;
    if (amount <= 0.0f) return true;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return false;
    float balance = ledger_sanitize_float(st->ledger[idx].balance);
    if (balance + 0.01f < amount) return false;
    st->ledger[idx].balance = ledger_sanitize_float(balance - amount);
    if (st->ledger[idx].balance < 0.0f) st->ledger[idx].balance = 0.0f;
    if (ship) ship->stat_credits_spent += amount;
    ledger_add_stat_u32(&st->ledger[idx].lifetime_credits_out, amount);
    return true;
}

void ledger_force_debit_by_pubkey(station_t *st, const uint8_t pubkey[32], float amount, ship_t *ship) {
    if (!isfinite(amount) || amount <= 0.0f) return;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return;
    st->ledger[idx].balance = ledger_sanitize_float(st->ledger[idx].balance - amount);
    if (ship) ship->stat_credits_spent += amount;
    ledger_add_stat_u32(&st->ledger[idx].lifetime_credits_out, amount);
}

/* Smelt-payout credit. Station keeps a 35% cut, supplier gets 65%.
 * Returns the actual amount credited so callers can emit accurate +N
 * UI events. Pre-Layer-A.1 anonymous players (zero pubkey) are not
 * credited; the supplier-cut amount stays on the station's pool. */
float ledger_credit_supply_amount_by_pubkey(station_t *st, const uint8_t pubkey[32], float ore_value) {
    if (!isfinite(ore_value) || ore_value <= 0.0f) return 0.0f;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return 0.0f;
    /* Station keeps 35% cut for smelting — supplier gets 65% */
    float supplier_share = ore_value * 0.65f;
    if (!isfinite(supplier_share) || supplier_share < 0.01f) return 0.0f;
    /* Pool is derived from -Σ(balance); crediting the supplier here
     * automatically pushes the station's net issuance more negative. */
    st->ledger[idx].balance = ledger_sanitize_float(st->ledger[idx].balance + supplier_share);
    st->ledger[idx].lifetime_supply = ledger_sanitize_float(st->ledger[idx].lifetime_supply + ore_value);
    ledger_add_stat_u32(&st->ledger[idx].lifetime_credits_in, supplier_share);
    return supplier_share;
}

void ledger_credit_supply_by_pubkey(station_t *st, const uint8_t pubkey[32], float ore_value) {
    (void)ledger_credit_supply_amount_by_pubkey(st, pubkey, ore_value);
}

void ledger_record_ore_sold(station_t *st, const uint8_t pubkey[32], uint32_t ore_units, uint8_t commodity) {
    if (!pubkey) return;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return;
    st->ledger[idx].lifetime_ore_units += ore_units;
    /* Track the top commodity sold to this station */
    st->ledger[idx].top_commodity = commodity;
}

void ledger_record_dock(station_t *st, const uint8_t pubkey[32], uint64_t tick) {
    if (!pubkey) return;
    int idx = ledger_find_or_create_by_pubkey(st, pubkey);
    if (idx < 0) return;
    /* Use total_docks==0 as the first-dock sentinel rather than
     * first_dock_tick==0: tick 0 is a valid initial-world-state
     * dock time, not a "no dock yet" marker. */
    if (st->ledger[idx].total_docks == 0) {
        st->ledger[idx].first_dock_tick = tick;
    }
    st->ledger[idx].last_dock_tick = tick;
    st->ledger[idx].total_docks++;
}

void emit_event(world_t *w, sim_event_t ev) {
    if (w->events.count < SIM_MAX_EVENTS) {
        w->events.events[w->events.count++] = ev;
    }
}

static void sim_interactions_clear(world_t *w) {
    if (w) w->interactions.count = 0;
}

void sim_emit_interaction(world_t *w, sim_interaction_t interaction) {
    if (!w) return;
    if (w->interactions.count >= SIM_MAX_INTERACTIONS) {
        /* Cargo links are durable gameplay ownership made visible. Furnace
         * fragments can fan out into two links each and exhaust the shared
         * visual buffer before cargo publication runs at the end of the
         * tick. Preserve every cargo link by evicting the newest lower-
         * priority interaction when the fixed wire budget is saturated. */
        if (interaction.visual ==
            SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR) {
            for (int i = w->interactions.count - 1; i >= 0; i--) {
                if (w->interactions.items[i].visual ==
                    SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR) {
                    continue;
                }
                w->interactions.items[i] = interaction;
                return;
            }
        }
        return;
    }
    w->interactions.items[w->interactions.count++] = interaction;
}

/* ================================================================== */
/* Hull definitions                                                   */
/* ================================================================== */

const hull_def_t HULL_DEFS[HULL_CLASS_COUNT] = {
    [HULL_CLASS_MINER] = {
        .name          = "Tug",
        .max_hull      = 100.0f,
        .accel         = 300.0f,
        .turn_speed    = 2.75f,
        .drag          = 0.45f,
        .cargo_capacity  = 24.0f,
        .ingot_capacity= 24.0f,
        .mining_rate   = 28.0f,
        .tractor_range = 150.0f,
        .ship_radius   = 16.0f,
        .render_scale  = 1.0f,
        .module_slots  = 3,
        .module_mask   = SHIP_MODULE_TRACTOR | SHIP_MODULE_LASER | SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_HAULER] = {
        .name          = "Freighter",
        .max_hull      = 150.0f,
        .accel         = 140.0f,
        .turn_speed    = 1.6f,
        .drag          = 0.55f,
        .cargo_capacity  = 72.0f,
        .ingot_capacity= 72.0f,
        .mining_rate   = 0.0f,
        .tractor_range = 150.0f,
        .ship_radius   = 22.0f,
        .render_scale  = 1.15f,
        .module_slots  = 2,
        .module_mask   = SHIP_MODULE_TRACTOR | SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_NPC_MINER] = {
        .name          = "Frame-2 Mining Workboat",
        .max_hull      = 100.0f,
        .accel         = 300.0f,
        .turn_speed    = 2.75f,
        .drag          = 0.45f,
        .cargo_capacity  = 24.0f,
        .ingot_capacity= 24.0f,
        .mining_rate   = 28.0f,
        .tractor_range = 150.0f,
        .ship_radius   = 16.0f,
        .render_scale  = 0.7f,
        .module_slots  = 2,
        .module_mask   = SHIP_MODULE_TRACTOR | SHIP_MODULE_LASER,
    },
    [HULL_CLASS_DRONE_TRACTOR] = {
        .name          = "Frame-1 Tractor Drone",
        .max_hull      = 55.0f,
        .accel         = 340.0f,
        .turn_speed    = 3.1f,
        .drag          = 0.50f,
        .cargo_capacity  = 24.0f,
        .ingot_capacity= 24.0f,
        .mining_rate   = 0.0f,
        .tractor_range = 145.0f,
        .ship_radius   = 11.0f,
        .render_scale  = 0.58f,
        .module_slots  = 1,
        .module_mask   = SHIP_MODULE_TRACTOR,
    },
    [HULL_CLASS_DRONE_LASER] = {
        .name          = "Frame-1 Laser Drone",
        .max_hull      = 55.0f,
        .accel         = 350.0f,
        .turn_speed    = 3.2f,
        .drag          = 0.48f,
        .cargo_capacity  = 24.0f,
        .ingot_capacity= 24.0f,
        .mining_rate   = 18.0f,
        .tractor_range = 0.0f,
        .ship_radius   = 11.0f,
        .render_scale  = 0.55f,
        .module_slots  = 1,
        .module_mask   = SHIP_MODULE_LASER,
    },
    [HULL_CLASS_DRONE_CARGO] = {
        .name          = "Frame-1 Cargo Drone",
        .max_hull      = 65.0f,
        .accel         = 260.0f,
        .turn_speed    = 2.5f,
        .drag          = 0.54f,
        .cargo_capacity  = 72.0f,
        .ingot_capacity= 72.0f,
        .mining_rate   = 0.0f,
        .tractor_range = 0.0f,
        .ship_radius   = 12.0f,
        .render_scale  = 0.62f,
        .module_slots  = 1,
        .module_mask   = SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_TRIANGLE] = {
        .name = "Pilot Triangle", .max_hull = 60.0f,
        .accel = 360.0f, .turn_speed = 3.25f, .drag = 0.48f,
        .cargo_capacity = 0.0f, .ingot_capacity = 0.0f,
        .mining_rate = 20.0f, .tractor_range = 130.0f,
        .ship_radius = 12.0f, .render_scale = 1.0f,
        .module_slots = 2, .module_mask = SHIP_MODULE_TRACTOR | SHIP_MODULE_LASER,
    },
    [HULL_CLASS_HAULER_2] = {
        .name = "Hauler", .max_hull = 125.0f,
        .accel = 205.0f, .turn_speed = 2.15f, .drag = 0.50f,
        .cargo_capacity = 48.0f, .ingot_capacity = 48.0f,
        .tractor_range = 155.0f, .ship_radius = 19.0f, .render_scale = 1.0f,
        .module_slots = 2, .module_mask = SHIP_MODULE_TRACTOR | SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_BUILDER] = {
        .name = "Builder", .max_hull = 155.0f,
        .accel = 180.0f, .turn_speed = 1.80f, .drag = 0.54f,
        .cargo_capacity = 48.0f, .ingot_capacity = 48.0f,
        .tractor_range = 185.0f, .ship_radius = 22.0f, .render_scale = 1.0f,
        .module_slots = 2, .module_mask = SHIP_MODULE_TRACTOR | SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_TENDER] = {
        .name = "Tender", .max_hull = 225.0f,
        .accel = 125.0f, .turn_speed = 1.35f, .drag = 0.56f,
        .cargo_capacity = 48.0f, .ingot_capacity = 48.0f,
        .tractor_range = 215.0f, .ship_radius = 29.0f, .render_scale = 1.0f,
        .module_slots = 2, .module_mask = SHIP_MODULE_TRACTOR | SHIP_MODULE_CARGO,
    },
    [HULL_CLASS_HEAVY] = {
        .name = "Heavy Freighter", .max_hull = 250.0f,
        .accel = 95.0f, .turn_speed = 1.10f, .drag = 0.58f,
        .cargo_capacity = 156.0f, .ingot_capacity = 156.0f,
        .tractor_range = 175.0f, .ship_radius = 29.0f, .render_scale = 1.0f,
        .module_slots = 2, .module_mask = SHIP_MODULE_TRACTOR | SHIP_MODULE_CARGO,
    },
};

/* ================================================================== */
/* Math / utility                                                     */
/* ================================================================== */

/* ================================================================== */
/* RNG -- thin wrappers over shared rng.h (pass &w->rng)             */
/* ================================================================== */


/* w_randf, w_rand_range, w_rand_int — moved to sim_asteroid.c (local copies) */

/* ================================================================== */
/* Spatial grid helpers                                                */
/* ================================================================== */

/* Sparse spatial hash — no world bounds, heap-allocated */

#if defined(SIGNAL_SPATIAL_GRID_TESTING)
static bool spatial_grid_test_allocation_failure_armed;
static uint32_t spatial_grid_test_successes_before_failure;

void spatial_grid_test_fail_allocation_after(
    uint32_t successful_allocations) {
    spatial_grid_test_allocation_failure_armed = true;
    spatial_grid_test_successes_before_failure = successful_allocations;
}

void spatial_grid_test_clear_allocation_failure(void) {
    spatial_grid_test_allocation_failure_armed = false;
    spatial_grid_test_successes_before_failure = 0u;
}

static bool spatial_grid_test_should_fail_allocation(void) {
    if (!spatial_grid_test_allocation_failure_armed) return false;
    if (spatial_grid_test_successes_before_failure > 0u) {
        spatial_grid_test_successes_before_failure--;
        return false;
    }
    spatial_grid_test_allocation_failure_armed = false;
    return true;
}
#endif

static void *spatial_grid_calloc(size_t count, size_t size) {
#if defined(SIGNAL_SPATIAL_GRID_TESTING)
    if (spatial_grid_test_should_fail_allocation()) return NULL;
#endif
    return calloc(count, size);
}

static void *spatial_grid_realloc(void *ptr, size_t size) {
#if defined(SIGNAL_SPATIAL_GRID_TESTING)
    if (spatial_grid_test_should_fail_allocation()) return NULL;
#endif
    return realloc(ptr, size);
}

static void spatial_grid_ensure(spatial_grid_t *g) {
    if (g->entries) return;
    g->capacity = SPATIAL_HASH_INITIAL_CAP;
    g->mask = g->capacity - 1;
    g->entries = (sparse_cell_entry_t *)spatial_grid_calloc(
        g->capacity, sizeof(sparse_cell_entry_t));
    if (!g->entries) {
        /* OOM — leave the grid empty; callers (get_or_create, lookup,
         * insert) check for NULL entries. Pair physics reconstructs its
         * bounded snapshot from active bodies when inserts overflow. */
        g->capacity = 0;
        g->mask = 0;
        g->occupied = 0;
        return;
    }
    for (uint32_t i = 0; i < g->capacity; i++)
        g->entries[i].key_x = INT32_MIN; /* empty sentinel */
    g->occupied = 0;
}

static void spatial_grid_clear(spatial_grid_t *g) {
    g->overflow_count = 0;
    if (!g->entries) return;
    for (uint32_t i = 0; i < g->capacity; i++) {
        g->entries[i].key_x = INT32_MIN;
        g->entries[i].cell.count = 0;
    }
    g->occupied = 0;
}

static void spatial_grid_destroy(spatial_grid_t *g) {
    if (!g) return;
    if (g->entries) {
        for (uint32_t i = 0; i < g->capacity; i++)
            free(g->entries[i].cell.indices);
    }
    free(g->entries);
    memset(g, 0, sizeof(*g));
}

static bool spatial_grid_grow(spatial_grid_t *g) {
    if (!g || !g->entries || g->capacity == 0) return false;
    if (g->capacity > UINT32_MAX / 2u) return false;

    uint32_t old_capacity = g->capacity;
    sparse_cell_entry_t *old_entries = g->entries;
    uint32_t new_capacity = old_capacity * 2u;
    sparse_cell_entry_t *new_entries =
        (sparse_cell_entry_t *)spatial_grid_calloc(
            new_capacity, sizeof(sparse_cell_entry_t));
    if (!new_entries) return false;

    for (uint32_t i = 0; i < new_capacity; i++)
        new_entries[i].key_x = INT32_MIN;

    g->entries = new_entries;
    g->capacity = new_capacity;
    g->mask = new_capacity - 1u;
    g->occupied = 0;

    for (uint32_t i = 0; i < old_capacity; i++) {
        const sparse_cell_entry_t *old = &old_entries[i];
        if (old->key_x == INT32_MIN) {
            /* Cleared slots retain their per-cell buffer for reuse.  Once the
             * hash table grows, those unused buffers no longer have an owner. */
            free(old->cell.indices);
            continue;
        }
        uint32_t h = ((uint32_t)old->key_x * 73856093u) ^
                     ((uint32_t)old->key_y * 19349663u);
        for (uint32_t probes = 0, slot = h & g->mask; probes < g->capacity;
             probes++, slot = (slot + 1u) & g->mask) {
            sparse_cell_entry_t *dst = &g->entries[slot];
            if (dst->key_x != INT32_MIN) continue;
            *dst = *old;
            g->occupied++;
            break;
        }
    }

    free(old_entries);
    return true;
}

static spatial_cell_t *spatial_grid_get_or_create(spatial_grid_t *g, int cx, int cy) {
    spatial_grid_ensure(g);
    if (!g->entries) return NULL; /* OOM — degrade gracefully */
    if ((g->occupied + 1u) * 4u >= g->capacity * 3u) {
        (void)spatial_grid_grow(g);
    }
    /* Mul in unsigned space — signed * 73856093 overflows for |cx| > 29 (UB). */
    uint32_t h = ((uint32_t)cx * 73856093u) ^ ((uint32_t)cy * 19349663u);
    for (uint32_t probes = 0, i = h & g->mask; probes < g->capacity;
         probes++, i = (i + 1) & g->mask) {
        sparse_cell_entry_t *e = &g->entries[i];
        if (e->key_x == INT32_MIN) {
            e->key_x = cx;
            e->key_y = cy;
            e->cell.count = 0;
            g->occupied++;
            return &e->cell;
        }
        if (e->key_x == cx && e->key_y == cy) return &e->cell;
    }
    return NULL;
}

static void spatial_grid_insert(spatial_grid_t *g, int idx, vec2 pos) {
    int cx, cy;
    spatial_grid_cell(g, pos, &cx, &cy);
    spatial_cell_t *cell = spatial_grid_get_or_create(g, cx, cy);
    if (!cell) {
        g->overflow_count++;
        return; /* OOM — pair planning falls back to the active body set. */
    }
    if (cell->count >= cell->capacity) {
        uint32_t next_capacity = cell->capacity > 0
            ? (uint32_t)cell->capacity * 2u
            : (uint32_t)SPATIAL_INITIAL_PER_CELL;
        if (next_capacity > SPATIAL_MAX_PER_CELL)
            next_capacity = SPATIAL_MAX_PER_CELL;
        if (next_capacity <= cell->capacity) {
            g->overflow_count++;
            return;
        }
        int16_t *next_indices = (int16_t *)spatial_grid_realloc(
            cell->indices, next_capacity * sizeof(*next_indices));
        if (!next_indices) {
            g->overflow_count++;
            return;
        }
        cell->indices = next_indices;
        cell->capacity = (uint16_t)next_capacity;
    }
    cell->indices[cell->count++] = (int16_t)idx;
}

void spatial_grid_build(world_t *w) {
    spatial_grid_t *g = &w->asteroid_grid;
    spatial_grid_ensure(g);
    spatial_grid_clear(g);
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        spatial_grid_insert(g, i, w->asteroids[i].pos);
    }
#ifndef NDEBUG
    if (g->overflow_count > 0 && (w->tick % 120u) == 0u) {
        printf("[spatial-grid] allocation overflow dropped=%u cap_per_cell=%u tick=%u\n",
               (unsigned)g->overflow_count,
               (unsigned)SPATIAL_MAX_PER_CELL,
               (unsigned)w->tick);
    }
#endif
}

/* ================================================================== */
/* Signal strength                                                    */
/* ================================================================== */

static void signal_grid_build(world_t *w); /* forward decl */

/*
 * Recompute signal_connected for all stations via flood-fill.
 * Root stations (indices 0-2, the relay-root ones) are always connected.
 * An outpost is connected if its signal_range overlaps a connected station.
 */
void rebuild_signal_chain(world_t *w) {
    /* Reset all */
    for (int s = 0; s < MAX_STATIONS; s++)
        w->stations[s].signal_connected = false;

    /* Root stations are always connected if active. Freeport is seeded,
     * but has no relay and therefore is not a signal-chain root. */
    for (int s = 0; s < SIGNAL_ROOT_STATION_COUNT && s < MAX_STATIONS; s++) {
        if (station_is_active(&w->stations[s]))
            w->stations[s].signal_connected = true;
    }

    /* Flood-fill: keep scanning until no new connections found */
    bool changed = true;
    while (changed) {
        changed = false;
        for (int s = 0; s < MAX_STATIONS; s++) {
            if (w->stations[s].signal_connected) continue;
            if (!station_is_active(&w->stations[s])) continue;
            /* Check if this station is within the signal range of any connected station */
            for (int o = 0; o < MAX_STATIONS; o++) {
                if (!w->stations[o].signal_connected) continue;
                float dist_sq = v2_dist_sq(w->stations[s].pos, w->stations[o].pos);
                float range = w->stations[o].signal_range;
                if (dist_sq < range * range) {
                    w->stations[s].signal_connected = true;
                    changed = true;
                    break;
                }
            }
        }
    }

    /* Rebuild the signal strength cache grid now that connectivity is settled. */
    signal_grid_build(w);
}

/* Unboosted signal — pure best-of per-station strength. Used for game
 * rules (outpost placement, planning) that don't want the overlap boost
 * to shrink the "fringe" where new stations can go. */
static float signal_strength_unboosted(const world_t *w, vec2 pos) {
    float best = 0.0f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_provides_signal(&w->stations[s])) continue;
        float dist = v2_len(v2_sub(pos, w->stations[s].pos));
        float strength = fmaxf(0.0f, 1.0f - (dist / w->stations[s].signal_range));
        if (strength > best) best = strength;
    }
    return best;
}

#define OFF_RELAY_DOCK_BEACON_RANGE 180.0f

/* Off-relay docks still need a short-range local beacon so launches don't
 * immediately fall into near-zero control. This does not reconnect the
 * station to the relay network; it only restores handling right at the berth. */
static bool station_emits_off_relay_dock_beacon(const station_t *st) {
    if (!st || !station_provides_docking(st) || st->planned || st->scaffold ||
        st->signal_range > 0.0f)
        return false;
    return true;
}

static float off_relay_dock_beacon_strength_at(vec2 beacon_pos, vec2 pos) {
    float dist = v2_len(v2_sub(pos, beacon_pos));
    return fmaxf(0.0f, 1.0f - dist / OFF_RELAY_DOCK_BEACON_RANGE);
}

static void signal_grid_build_off_relay_beacons(world_t *w) {
    signal_grid_t *sg = &w->signal_cache;
    sg->beacon_count = 0;
    sg->beacon_valid = true;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_emits_off_relay_dock_beacon(st)) continue;
        for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
            const station_module_t *module = &st->modules[i];
            if (module->scaffold || module->type != MODULE_DOCK) continue;
            if (sg->beacon_count >= SIGNAL_BEACON_MAX) return;
            sg->beacons[sg->beacon_count++] =
                module_world_pos_ring(st, module->ring, module->slot);
        }
    }
}

static float off_relay_dock_beacon_strength_scan(const station_t *st, vec2 pos) {
    if (!station_emits_off_relay_dock_beacon(st)) return 0.0f;
    float best = 0.0f;
    for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
        const station_module_t *module = &st->modules[i];
        if (module->scaffold || module->type != MODULE_DOCK) continue;
        vec2 dock_pos = module_world_pos_ring(st, module->ring, module->slot);
        float strength = off_relay_dock_beacon_strength_at(dock_pos, pos);
        if (strength > best) best = strength;
    }
    return best;
}

static float off_relay_dock_beacon_strength_world(const world_t *w, vec2 pos) {
    if (!w) return 0.0f;
    const signal_grid_t *sg = &w->signal_cache;
    float best = 0.0f;
    if (sg->beacon_valid) {
        for (uint16_t i = 0; i < sg->beacon_count; i++) {
            float strength = off_relay_dock_beacon_strength_at(sg->beacons[i], pos);
            if (strength > best) best = strength;
        }
        return best;
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        float strength = off_relay_dock_beacon_strength_scan(&w->stations[s], pos);
        if (strength > best) best = strength;
    }
    return best;
}

/* Raw signal computation — scans all stations. Used to build the cache
 * and as fallback for positions outside the cached grid.
 *
 * Overlap boost: when multiple connected stations cover the same position
 * their signal reinforces each other. The effective strength is the best
 * per-station strength multiplied by min(overlap_count, 3) and clamped to
 * 1.0. So two overlapping stations give a 2× boost (extending the reliable
 * band further out of each circle), three-or-more overlapping stations
 * cap at 3×, and additional stations past that don't stack further. A
 * station alone (count = 1) is unchanged. */
static float signal_strength_raw(const world_t *w, vec2 pos) {
    float best = 0.0f;
    int overlap_count = 0;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_provides_signal(&w->stations[s])) continue;
        float dist = v2_len(v2_sub(pos, w->stations[s].pos));
        float strength = fmaxf(0.0f, 1.0f - (dist / w->stations[s].signal_range));
        if (strength > 0.0f) overlap_count++;
        if (strength > best) best = strength;
    }
    float signal = best;
    if (overlap_count > 1) {
        int boost = overlap_count < 3 ? overlap_count : 3;
        signal = fminf(1.0f, best * (float)boost);
    }

    float beacon = off_relay_dock_beacon_strength_world(w, pos);
    if (beacon > signal) signal = beacon;
    return signal;
}

/* Build/rebuild the signal cache grid. Called after topology changes
 * (station activation, signal chain rebuild). O(GRID² × N_stations)
 * but runs infrequently — only on structural world changes. */
static void signal_grid_build(world_t *w) {
    signal_grid_t *sg = &w->signal_cache;
    signal_grid_build_off_relay_beacons(w);
    if (!sg->strength) {
        sg->strength = (float *)calloc((size_t)SIGNAL_GRID_DIM * SIGNAL_GRID_DIM, sizeof(float));
        if (!sg->strength) return;
    }
    /* Center grid on station centroid so it covers the active network */
    float cx = 0.0f, cy = 0.0f;
    int n = 0;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_provides_signal(&w->stations[s])) continue;
        cx += w->stations[s].pos.x;
        cy += w->stations[s].pos.y;
        n++;
    }
    if (n > 0) { cx /= (float)n; cy /= (float)n; }
    sg->offset_x = (SIGNAL_GRID_DIM * SIGNAL_CELL_SIZE) * 0.5f - cx;
    sg->offset_y = (SIGNAL_GRID_DIM * SIGNAL_CELL_SIZE) * 0.5f - cy;
    for (int y = 0; y < SIGNAL_GRID_DIM; y++) {
        for (int x = 0; x < SIGNAL_GRID_DIM; x++) {
            float wx = ((float)x + 0.5f) * SIGNAL_CELL_SIZE - sg->offset_x;
            float wy = ((float)y + 0.5f) * SIGNAL_CELL_SIZE - sg->offset_y;
            sg->strength[y * SIGNAL_GRID_DIM + x] = signal_strength_raw(w, v2(wx, wy));
        }
    }
    sg->valid = true;
}

/* O(1) signal lookup via cached grid with bilinear interpolation.
 * Falls back to raw computation for out-of-bounds positions or
 * when the cache hasn't been built yet. */
float signal_strength_at(const world_t *w, vec2 pos) {
    float dock_beacon = off_relay_dock_beacon_strength_world(w, pos);
    const signal_grid_t *sg = &w->signal_cache;
    if (!sg->valid || !sg->strength) {
        float raw = signal_strength_raw(w, pos);
        return dock_beacon > raw ? dock_beacon : raw;
    }

    /* Map world position to continuous grid coordinate. */
    float gx = (pos.x + sg->offset_x) / SIGNAL_CELL_SIZE - 0.5f;
    float gy = (pos.y + sg->offset_y) / SIGNAL_CELL_SIZE - 0.5f;

    /* Bounds check — fall back to raw for positions outside the grid. */
    if (gx < 0.0f || gy < 0.0f ||
        gx >= (float)(SIGNAL_GRID_DIM - 1) || gy >= (float)(SIGNAL_GRID_DIM - 1)) {
        float raw = signal_strength_raw(w, pos);
        return dock_beacon > raw ? dock_beacon : raw;
    }

    /* Bilinear interpolation from the 4 nearest cell centers. */
    int x0 = (int)gx, y0 = (int)gy;
    float fx = gx - (float)x0, fy = gy - (float)y0;
    float s00 = sg->strength[y0 * SIGNAL_GRID_DIM + x0];
    float s10 = sg->strength[y0 * SIGNAL_GRID_DIM + x0 + 1];
    float s01 = sg->strength[(y0 + 1) * SIGNAL_GRID_DIM + x0];
    float s11 = sg->strength[(y0 + 1) * SIGNAL_GRID_DIM + x0 + 1];
    float top = s00 + (s10 - s00) * fx;
    float bot = s01 + (s11 - s01) * fx;
    float signal = top + (bot - top) * fy;
    return dock_beacon > signal ? dock_beacon : signal;
}

/* ================================================================== */
/* Station construction                                               */
/* ================================================================== */

int outpost_plan_slot(const world_t *w, vec2 pos) {
    int slot = OUTPOST_PLAN_FULL;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_exists(st) || st->planned) {
            if (s >= SIGNAL_FIRST_OUTPOST_INDEX && slot < 0) slot = s;
            continue;
        }
        if (v2_dist_sq(st->pos, pos) < OUTPOST_MIN_DISTANCE * OUTPOST_MIN_DISTANCE)
            return OUTPOST_PLAN_TOO_CLOSE;
    }
    /* Overlap boosts ship handling, never the blueprint exclusion zone. */
    float strength = signal_strength_unboosted(w, pos);
    if (!(strength > 0.0f)) return OUTPOST_PLAN_NO_SIGNAL;
    if (strength >= OUTPOST_MAX_SIGNAL) return OUTPOST_PLAN_TOO_DEEP;
    return slot;
}

bool can_place_outpost(const world_t *w, vec2 pos) {
    /* Unboosted signal is the planning reference. The overlap boost
     * applies to player-facing signal quality; for placement it would
     * otherwise inflate the "settled ring" and shrink the fringe below
     * what this rule is trying to preserve. */
    float sig = signal_strength_unboosted(w, pos);
    if (sig <= 0.0f) return false;
    /* Must NOT be deep inside an existing station's coverage — forces
     * new outposts to the fringe so the network extends instead of
     * stacking on the starter ring. */
    if (sig >= OUTPOST_MAX_SIGNAL) return false;
    /* Must not overlap existing stations */
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_exists(&w->stations[s])) continue;
        if (v2_dist_sq(pos, w->stations[s].pos) < OUTPOST_MIN_DISTANCE * OUTPOST_MIN_DISTANCE) return false;
    }
    /* Must have a free station slot */
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (!station_exists(&w->stations[s])) return true;
    }
    return false;
}

static bool ship_manifest_unit_trusted_at_station(
    const world_t *w, const ship_t *ship, uint16_t index, int station_index);

static bool cargo_unit_pub_nonzero(const cargo_unit_t *unit) {
    static const uint8_t zero[32] = {0};
    return unit && memcmp(unit->pub, zero, sizeof(zero)) != 0;
}

/* A player delivered these frames; `deliverer_pubkey` is the player's
 * verified identity pubkey or all zeros. */
static bool emit_station_construction_contributions(
    world_t *w, station_t *st, int station_idx,
    const cargo_unit_t *units, size_t unit_count,
    float progress_before, const uint8_t deliverer_pubkey[32]) {
    if (!w || !st || !units || !deliverer_pubkey || unit_count == 0 ||
        unit_count > CHAIN_LOG_BATCH_MAX_EVENTS) {
        return false;
    }
    chain_payload_construction_player_t
        players[CHAIN_LOG_BATCH_MAX_EVENTS];
    chain_log_batch_event_t
        events[CHAIN_LOG_BATCH_MAX_EVENTS];
    memset(players, 0, sizeof(players));
    memset(events, 0, sizeof(events));
    for (size_t i = 0; i < unit_count; i++) {
        if (!cargo_unit_pub_nonzero(&units[i])) return false;
        memcpy(players[i].deliverer_pubkey, deliverer_pubkey,
               sizeof(players[i].deliverer_pubkey));
        chain_payload_construction_t *payload = &players[i].base;
        memcpy(payload->cargo_pub, units[i].pub,
               sizeof(payload->cargo_pub));
        payload->target_kind = CONSTRUCTION_TARGET_STATION;
        payload->station_index =
            (station_idx >= 0 && station_idx <= 255)
                ? (uint8_t)station_idx : 0xff;
        payload->module_index = 0xff;
        payload->module_type = 0xff;
        payload->commodity = COMMODITY_FRAME;
        payload->deliverer = CONSTRUCTION_DELIVERER_PLAYER;
        payload->target_id =
            (station_idx >= 0) ? (uint64_t)station_idx : 0u;
        payload->contributed_units = 1.0f;
        payload->progress_after = scaffold_progress_for_units(
            (int)lroundf(progress_before * SCAFFOLD_MATERIAL_NEEDED) +
            (int)i + 1);
        events[i] = (chain_log_batch_event_t){
            .type = CHAIN_EVT_CONSTRUCTION,
            .payload = &players[i],
            .payload_len = (uint16_t)sizeof(players[i]),
        };
    }
    chain_log_append_result_t appended =
        chain_log_emit_batch(w, st, events, unit_count);
    return appended.status == CHAIN_LOG_APPEND_OK &&
           appended.event_count == (uint16_t)unit_count;
}

/* add_module_at, activate_outpost, begin_module_construction*,
 * step_module_delivery, step_module_activation → sim_construction.c
 * module_build_material, module_build_cost, station_sells_scaffold
 *   → sim_construction.c / sim_construction.h */

static void step_scaffold_delivery(world_t *w, server_player_t *sp) {
    if (!sp->docked) return;
    station_t *st = &w->stations[sp->current_station];
    if (!st->scaffold) return;
    int delivered_before = scaffold_units_delivered(st);
    int needed = scaffold_units_needed(st);
    if (needed <= 0) {
        /* Every frame is in: a scaffold saved with drifted float progress
         * finishes here. The frames were already delivered, so no one is
         * named as the finisher. */
        st->scaffold_progress = 1.0f;
        activate_outpost(w, sp->current_station,
                         OUTPOST_COMPLETION_PLAYER_DELIVERY, NULL);
        return;
    }
    if (needed > CHAIN_LOG_BATCH_MAX_EVENTS)
        needed = CHAIN_LOG_BATCH_MAX_EVENTS;

    cargo_unit_t units[CHAIN_LOG_BATCH_MAX_EVENTS] = {{0}};
    int selected = 0;
    for (uint16_t i = 0; i < sp->ship->manifest.count; i++) {
        if (sp->ship->manifest.units[i].commodity !=
            (uint8_t)COMMODITY_FRAME) continue;
        if (ship_manifest_unit_trusted_at_station(
                w, sp->ship, i, sp->current_station)) {
            units[selected++] = sp->ship->manifest.units[i];
            if (selected >= needed) break;
        }
    }
    if (selected <= 0) return;

    cargo_store_t staged_ship = {0};
    if (!cargo_store_clone(
            &staged_ship, &sp->ship->cargo_store)) {
        return;
    }
    for (int i = 0; i < selected; i++) {
        int idx = manifest_find(
            &staged_ship.manifest, units[i].pub);
        if (idx < 0) {
            cargo_store_cleanup(&staged_ship);
            return;
        }
        cargo_unit_t removed = {0};
        cargo_receipt_chain_t chain = {0};
        if (!cargo_store_remove_with_chain(
                &staged_ship, (uint16_t)idx,
                &removed, &chain) ||
            memcmp(removed.pub, units[i].pub,
                   sizeof(removed.pub)) != 0) {
            cargo_store_cleanup(&staged_ship);
            return;
        }
    }
    uint8_t deliverer[32] = {0};
    (void)server_player_copy_verified_pubkey(sp, deliverer);
    if (!emit_station_construction_contributions(
            w, st, sp->current_station, units,
            (size_t)selected, st->scaffold_progress, deliverer)) {
        cargo_store_cleanup(&staged_ship);
        return;
    }

    cargo_store_cleanup(&sp->ship->cargo_store);
    sp->ship->cargo_store = staged_ship;
    memset(&staged_ship, 0, sizeof(staged_ship));
    /* Loose/towed pods have no receipt sidecar. They cannot satisfy a
     * provenance-sensitive construction input and remain untouched. */
    ship_finished_sync(sp->ship, COMMODITY_FRAME);
    st->scaffold_progress =
        scaffold_progress_for_units(delivered_before + selected);
    SIM_LOG("[sim] player %d delivered %d frames to scaffold %d (progress %.0f%%)\n",
            sp->id, selected, sp->current_station,
            st->scaffold_progress * 100.0f);
    if (st->scaffold_progress >= 1.0f) {
        activate_outpost(w, sp->current_station,
                         OUTPOST_COMPLETION_PLAYER_DELIVERY, deliverer);
    }
}

/* Generate a frontier-flavored name from a world position hash.
 * Used by tow-founded outposts. */
static void generate_outpost_name(char *out, size_t out_size, vec2 pos, int slot) {
    static const char *prefixes[] = {
        "Far", "Deep", "Outer", "Edge", "Inner", "High", "Low", "Near",
        "Mid", "Upper", "Lower", "North", "South",
        "Void", "Drift", "Pale", "Dim", "Faint", "Thin", "Hollow",
        "Blank", "Null", "Silent", "Still", "Quiet", "Hush",
        "Iron", "Rust", "Ash", "Slag", "Ore", "Copper", "Tin",
        "Lead", "Salt", "Flint", "Basalt", "Granite", "Cobalt",
        "Carbon", "Nickel", "Sulfur", "Zinc",
        "Cold", "Dark", "Red", "Black", "Grey", "White", "Burnt",
        "Ember", "Cinder", "Frost", "Char",
        "Grim", "Last", "Lost", "Worn", "Lone", "Stark", "Bleak",
        "Gaunt", "Bare", "Stern", "Hard", "Grit", "Dusk", "Dawn",
        "Wane", "Rift", "Brink", "Fringe", "Verge", "Scarp",
        "Sol", "Arc", "Zenith", "Nadir", "Apex", "Nova", "Vega",
        "Polar", "Umbra", "Halo", "Corona", "Nebula",
        "Bolt", "Rivet", "Weld", "Truss", "Strut", "Keel",
        "Anvil", "Hammer", "Crucible",
    };
    static const char *suffixes[] = {
        "Reach", "Point", "Gate", "Rock", "Ridge", "Ledge",
        "Spur", "Pike", "Notch", "Gap", "Pass", "Shelf",
        "Rim", "Crest", "Bluff", "Mesa", "Knoll", "Butte",
        "Anchor", "Post", "Haven", "Hold", "Watch", "Keep",
        "Fort", "Camp", "Rest", "Berth", "Dock", "Pier",
        "Mooring", "Station", "Depot", "Outpost",
        "Forge", "Yard", "Works", "Mill", "Foundry", "Smelter",
        "Refinery", "Quarry", "Pit", "Mine", "Shaft", "Kiln",
        "Furnace", "Press", "Crucible",
        "Light", "Mark", "Beacon", "Signal", "Relay", "Spark",
        "Flare", "Pulse", "Lantern", "Lamp",
        "Well", "Spring", "Basin", "Cistern", "Trough",
        "Cairn", "Marker", "Waypoint", "Crossing", "Threshold",
        "Border", "Margin", "Line", "Terminus",
        "Hollow", "Shelter", "Cove", "Nook", "Pocket", "Nest",
    };
    enum { NUM_PREFIXES = sizeof(prefixes) / sizeof(prefixes[0]) };
    enum { NUM_SUFFIXES = sizeof(suffixes) / sizeof(suffixes[0]) };
    /* Use memcpy to bit-cast floats to uint32 — avoids UB from
     * negative float → unsigned int conversion. */
    float fx = pos.x * 7.13f, fy = pos.y * 13.37f;
    uint32_t hx, hy;
    memcpy(&hx, &fx, sizeof(hx));
    memcpy(&hy, &fy, sizeof(hy));
    uint32_t h = hx ^ hy ^ (uint32_t)slot;
    h ^= h >> 16; h *= 0x45d9f3bu; h ^= h >> 16;
    int pi = (int)(h % NUM_PREFIXES);
    int si = (int)((h >> 8) % NUM_SUFFIXES);
    snprintf(out, out_size, "%s %s", prefixes[pi], suffixes[si]);
}

/* point_within_signal_margin → sim_asteroid.c (local helper) */

/* ================================================================== */
/* Commodity / ship helpers                                           */
/* ================================================================== */

static void clear_ship_cargo(ship_t *s) {
    if (!s) return;
    memset(s->cargo, 0, sizeof(s->cargo));
    cargo_store_cleanup(&s->cargo_store);
    (void)ship_manifest_bootstrap(s);
}

/* ================================================================== */
/* Station helpers                                                    */
/* ================================================================== */

/* Forward declarations for module-based docking */
static int station_dock_count(const station_t *st);
static int station_berth_count(const station_t *st);
static vec2 dock_berth_pos(const station_t *st, int berth);
static float dock_berth_angle(const station_t *st, int berth);
static int find_best_berth(const world_t *w, const station_t *st, int station_idx, vec2 ship_pos);
static vec2 station_module_cargo_mouth(const station_t *st,
                                       const station_module_t *module,
                                       const cargo_pod_t *pod);
static vec2 station_module_cargo_hold_anchor(const world_t *w,
                                             const station_t *st,
                                             int station_idx,
                                             int module_idx,
                                             const cargo_pod_t *pod,
                                             vec2 base_anchor,
                                             bool compact_lane);

/* Asteroid lifecycle, dynamics, fracture → sim_asteroid.c
 * sim_can_smelt_ore, sim_step_refinery_production, sim_step_station_production,
 * step_furnace_smelting, step_module_flow, step_module_delivery
 *   → sim_production.c */

/* Approach target: aim for the inner dock gap lane nearest `from`, not
 * the dock module body. This is the last station-local waypoint before
 * an NPC is considered docked. Outside ships should route through
 * station_entry_target() first so they cross the outer rings through the
 * station roadway instead of cutting straight at an inner dock. */
vec2 station_approach_target(const station_t *st, vec2 from) {
    float best_d = 1e18f;
    vec2 best_pos = st->pos;
    bool yard = station_has_yard_berths(st);
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type != MODULE_DOCK) continue;
        if (st->modules[i].scaffold) continue;
        int ring = st->modules[i].ring;
        int slot = st->modules[i].slot;
        if (yard && ring != 1) {
            float angle = module_angle_ring(st, ring, slot) - module_angle_ring(st, 1, 0);
            if (angle < 0.0f) angle += TWO_PI_F;
            slot = (int)floorf(angle * (3.0f / TWO_PI_F) + 0.5f) % 3;
            ring = 1;
        }
        float r = STATION_RING_RADIUS[ring] + 80.0f;
        vec2 mp = station_dock_lane_pos(st, ring, slot, r);
        float d = v2_dist_sq(from, mp);
        if (d < best_d) { best_d = d; best_pos = mp; }
    }
    return best_pos;
}

/* Entry target: the outside mouth of the outermost occupied ring's open
 * roadway. This is the first waypoint for ships entering a station whose
 * dock lives on an inner ring, such as Kepler. */
vec2 station_entry_target(const station_t *st, vec2 from) {
    if (station_has_yard_berths(st)) {
        vec2 approach = station_approach_target(st, from);
        vec2 lane = v2_norm(v2_sub(approach, st->pos));
        float radius = station_collision_envelope_radius(st) + 160.0f;
        return v2_add(st->pos, v2_scale(lane, radius));
    }
    int outer_ring = station_max_ring(st);
    int road_ring = outer_ring;
    while (road_ring > 1 && ring_module_count(st, road_ring) <= 1)
        road_ring--;
    if (road_ring >= 1 && road_ring <= STATION_NUM_RINGS) {
        float r = STATION_RING_RADIUS[outer_ring] + 160.0f;
        if (station_ring_open_gap_lane(st, road_ring, NULL, NULL))
            return station_ring_open_gap_lane_pos(st, road_ring, r);
    }

    /* No ring roadway: use a stable fallback outside the docking halo. */
    float r = st->dock_radius + 160.0f;
    if (r < st->radius + 160.0f) r = st->radius + 160.0f;
    return v2_add(st->pos, v2(r, 0.0f));
}

/* Exit target: clear the inner dock lane if needed, then route to the
 * same outer roadway mouth used for entry. */
vec2 station_exit_target(const station_t *st, vec2 from) {
    if (station_has_yard_berths(st)) {
        float radius = station_collision_envelope_radius(st) + 160.0f;
        vec2 local = v2_sub(from, st->pos);
        vec2 lane = v2(0.0f, 0.0f);
        float best = -1e18f;
        for (int arm = 0; arm < 3; arm++) {
            vec2 gap = v2_from_angle(module_angle_ring(st, 1, arm) - PI_F / 3.0f);
            float alignment = v2_dot(local, gap);
            if (alignment <= best) continue;
            best = alignment;
            lane = gap;
        }
        if (v2_len(local) < STATION_RING_RADIUS[1] && v2_dot(v2_norm(local), lane) < 0.9f)
            radius = STATION_RING_RADIUS[1] - 40.0f;
        return v2_add(st->pos, v2_scale(lane, radius));
    }
    int best_i = -1;
    float best_d = 1e18f;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type != MODULE_DOCK) continue;
        if (st->modules[i].scaffold) continue;
        vec2 mp = module_world_pos_ring(st, st->modules[i].ring, st->modules[i].slot);
        float d = v2_dist_sq(from, mp);
        if (d < best_d) { best_d = d; best_i = i; }
    }
    if (best_i < 0) {
        return station_entry_target(st, from);
    }
    int ring = st->modules[best_i].ring;
    int slot = st->modules[best_i].slot;
    float inner_r = STATION_RING_RADIUS[ring] - 60.0f;
    if (inner_r < st->radius + 80.0f) inner_r = st->radius + 80.0f;
    vec2 inner_lane = station_dock_lane_pos(st, ring, slot, inner_r);
    float from_r = v2_len(v2_sub(from, st->pos));
    if (from_r < STATION_RING_RADIUS[ring] - 20.0f &&
        v2_dist_sq(from, inner_lane) > 80.0f * 80.0f) {
        return inner_lane;
    }
    return station_entry_target(st, from);
}

/* ================================================================== */
/* Player ship helpers                                                */
/* ================================================================== */

/* ship_forward, ship_muzzle: see ship.h/c */

/* try_spend_credits removed — all spending goes through ledger_spend */

void anchor_ship_in_station(server_player_t *sp, world_t *w) {
    if (!sp) return;
    if (!w || sp->current_station < 0 || sp->current_station >= MAX_STATIONS ||
        !station_exists(&w->stations[sp->current_station])) {
        sp->dock_berth = 0;
        sp->ship->vel = v2(0.0f, 0.0f);
        return;
    }
    const station_t *st = &w->stations[sp->current_station];
    /* Assign a dock berth and position ship there */
    int nberths = station_berth_count(st);
    if (nberths > 0) {
        if (sp->dock_berth < 0 || sp->dock_berth >= nberths)
            sp->dock_berth = sp->id % nberths;
        sp->ship->pos = dock_berth_pos(st, sp->dock_berth);
        sp->ship->angle = dock_berth_angle(st, sp->dock_berth);
    } else {
        /* Fallback: no dock modules, park near center */
        const hull_def_t *hull = ship_hull_def(sp->ship);
        sp->ship->pos = v2_add(st->pos, v2(0.0f, -(st->radius + hull->ship_radius + STATION_DOCK_APPROACH_OFFSET)));
    }
    sp->ship->vel = v2(0.0f, 0.0f);
}

static void apply_ship_damage(world_t *w, server_player_t *sp, float damage);
static void release_towed_scaffold(world_t *w, server_player_t *sp);
static void player_detach_all_tow_targets(world_t *w, server_player_t *sp);
static void sync_docked_towed_pods(world_t *w, server_player_t *sp);
static float apply_scaffold_tow_physics(server_player_t *sp,
                                        scaffold_t *sc,
                                        float dt);
static bool find_nearest_open_slot(const station_t *st, vec2 pos,
                                   module_type_t type,
                                   int *out_ring, int *out_slot);

static float player_station_balance_at(const world_t *w,
                                       const server_player_t *sp,
                                       int station_idx) {
    if (!w || !sp || station_idx < 0 || station_idx >= MAX_STATIONS)
        return 0.0f;
    const station_t *st = &w->stations[station_idx];
    if (server_player_can_use_pubkey_persistence(sp))
        return ledger_balance_by_pubkey(st, sp->pubkey);
    return ledger_balance(st, sp->session_token);
}

static void emit_dock_balance_response(world_t *w,
                                       server_player_t *sp,
                                       int station_idx) {
    if (!w || !sp || station_idx < 0 || station_idx >= MAX_STATIONS)
        return;
    if (!station_is_active(&w->stations[station_idx])) return;
    float balance = player_station_balance_at(w, sp, station_idx);
    if (balance <= 0.5f) return;
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_HAIL_RESPONSE,
        .player_id = sp->id,
        .hail_response = {
            .station = station_idx,
            .credits = balance,
            .contract_index = -1,
        },
    });
}

static void dock_ship(world_t *w, server_player_t *sp) {
    if (sp->nearby_station >= 0) sp->current_station = sp->nearby_station;
    sp->docked = true;
    sp->in_dock_range = true;
    /* Release towed scaffold on dock — can't tow while docked */
    if (sp->ship->towed_scaffold >= 0) release_towed_scaffold(w, sp);
    /* Keep ship at its current position (already in dock range) — just stop it */
    sp->ship->vel = v2(0.0f, 0.0f);
    sync_docked_towed_pods(w, sp);
    SIM_LOG("[sim] player %d docked at station %d\n", sp->id, sp->current_station);
    /* Track dock event for relationship data (#257). w->time is a
     * float — explicitly cast to the uint64_t tick parameter. */
    if (sp->current_station >= 0 && server_player_can_use_pubkey_persistence(sp)) {
        ledger_record_dock(&w->stations[sp->current_station], sp->pubkey,
                            (uint64_t)w->time);
    }
    /* Gossip-contract dock handshake: bidirectional set-union with the
     * station's known pool. Player ships are couriers in the gossip
     * protocol exactly like NPC haulers. The contract menu the player
     * sees post-dock is sourced from the player's own knowledge view. */
    if (sp->current_station >= 0) {
        gossip_dock_handshake(w, sp->current_station,
                              &sp->ship->knowledge);
        emit_dock_balance_response(w, sp, sp->current_station);
    }
    emit_event(w, (sim_event_t){.type = SIM_EVENT_DOCK, .player_id = sp->id});
}

/* ================================================================== */
/* Contract-origin ship assets                                        */
/* ================================================================== */

static uint16_t ship_slot_next_generation(uint16_t generation) {
    generation++;
    if (generation == 0) generation = 1;
    return generation;
}

entity_ref_t world_ship_ref_for_slot(const world_t *w, int ship_slot) {
    if (!w || ship_slot < 0 || ship_slot >= WORLD_SHIP_CAP ||
        !w->ships[ship_slot].active || w->ships[ship_slot].generation == 0) {
        return entity_ref_none();
    }
    return (entity_ref_t){
        .kind = ENTITY_KIND_SHIP,
        .index = (int16_t)ship_slot,
        .part = -1,
        .generation = w->ships[ship_slot].generation,
    };
}

ship_t *world_ship_resolve(world_t *w, entity_ref_t ref) {
    if (!w || ref.kind != ENTITY_KIND_SHIP || ref.index < 0 ||
        ref.index >= WORLD_SHIP_CAP || ref.generation == 0) {
        return NULL;
    }
    ship_slot_t *slot = &w->ships[ref.index];
    return slot->active && slot->generation == ref.generation
        ? &slot->component : NULL;
}

const ship_t *world_ship_resolve_const(const world_t *w, entity_ref_t ref) {
    if (!w || ref.kind != ENTITY_KIND_SHIP || ref.part != -1 ||
        ref.index < 0 || ref.index >= WORLD_SHIP_CAP ||
        ref.generation == 0) {
        return NULL;
    }
    const ship_slot_t *slot = &w->ships[ref.index];
    if (!slot->active || slot->generation != ref.generation) return NULL;
    return &slot->component;
}

static bool world_nonship_entity_active(const world_t *w, entity_kind_t kind,
                                        int index, int part) {
    if (!w) return false;
    switch (kind) {
    case ENTITY_KIND_ASTEROID:
        return index >= 0 && index < MAX_ASTEROIDS && part == -1 &&
               w->asteroids[index].active;
    case ENTITY_KIND_CARGO_POD:
        return index >= 0 && index < MAX_CARGO_PODS && part == -1 &&
               w->cargo_pods[index].active;
    case ENTITY_KIND_SCAFFOLD:
        return index >= 0 && index < MAX_SCAFFOLDS && part == -1 &&
               w->scaffolds[index].active;
    case ENTITY_KIND_STATION_MODULE:
        return index >= 0 && index < MAX_STATIONS && part >= 0 &&
               part < w->stations[index].module_count &&
               part < MAX_MODULES_PER_STATION &&
               station_exists(&w->stations[index]);
    default:
        return false;
    }
}

static bool world_nonship_generation_storage(
    world_t *w, entity_kind_t kind, int index, int part,
    uint16_t **out_generation, bool **out_live) {
    if (!w || !out_generation || !out_live) return false;
    switch (kind) {
    case ENTITY_KIND_ASTEROID:
        if (index < 0 || index >= MAX_ASTEROIDS || part != -1) return false;
        *out_generation = &w->asteroid_generation[index];
        *out_live = &w->asteroid_generation_live[index];
        return true;
    case ENTITY_KIND_CARGO_POD:
        if (index < 0 || index >= MAX_CARGO_PODS || part != -1) return false;
        *out_generation = &w->cargo_pod_generation[index];
        *out_live = &w->cargo_pod_generation_live[index];
        return true;
    case ENTITY_KIND_SCAFFOLD:
        if (index < 0 || index >= MAX_SCAFFOLDS || part != -1) return false;
        *out_generation = &w->scaffold_generation[index];
        *out_live = &w->scaffold_generation_live[index];
        return true;
    case ENTITY_KIND_STATION_MODULE:
        if (index < 0 || index >= MAX_STATIONS || part < 0 ||
            part >= MAX_MODULES_PER_STATION) return false;
        *out_generation = &w->station_module_generation[index][part];
        *out_live = &w->station_module_generation_live[index][part];
        return true;
    default:
        return false;
    }
}

entity_ref_t world_entity_ref_for_slot(world_t *w, entity_kind_t kind,
                                       int index, int part) {
    if (!w) return entity_ref_none();
    if (kind == ENTITY_KIND_SHIP) return world_ship_ref_for_slot(w, index);
    uint16_t *generation = NULL;
    bool *generation_live = NULL;
    if (!world_nonship_generation_storage(
            w, kind, index, part, &generation, &generation_live) ||
        !world_nonship_entity_active(w, kind, index, part)) {
        if (generation_live) *generation_live = false;
        return entity_ref_none();
    }
    if (!*generation_live) {
        *generation = ship_slot_next_generation(*generation);
        *generation_live = true;
    }
    return (entity_ref_t){
        .kind = (uint8_t)kind,
        .index = (int16_t)index,
        .part = (int16_t)part,
        .generation = *generation,
    };
}

bool world_entity_ref_is_live(const world_t *w, entity_ref_t ref) {
    if (!w || entity_ref_is_none(ref)) return false;
    if (ref.kind == ENTITY_KIND_SHIP)
        return world_ship_resolve_const(w, ref) != NULL;
    if (!world_nonship_entity_active(
            w, (entity_kind_t)ref.kind, ref.index, ref.part)) return false;
    world_t *mutable_world = (world_t *)w;
    uint16_t *generation = NULL;
    bool *generation_live = NULL;
    if (!world_nonship_generation_storage(
            mutable_world, (entity_kind_t)ref.kind, ref.index, ref.part,
            &generation, &generation_live)) return false;
    return *generation_live && *generation == ref.generation;
}

static tractor_binding_t tractor_binding_for_source(entity_ref_t source) {
    tractor_binding_t binding;
    tractor_binding_clear(&binding);
    if (source.kind == ENTITY_KIND_SHIP) {
        if (source.index >= WORLD_PLAYER_SHIP_BASE &&
            source.index < WORLD_NPC_SHIP_BASE) {
            binding.kind = TRACTOR_SOURCE_PLAYER;
            binding.source_index =
                (int16_t)(source.index - WORLD_PLAYER_SHIP_BASE);
        } else if (source.index >= WORLD_NPC_SHIP_BASE &&
                   source.index < WORLD_SHIP_CAP) {
            binding.kind = TRACTOR_SOURCE_NPC;
            binding.source_index =
                (int16_t)(source.index - WORLD_NPC_SHIP_BASE);
        }
        binding.source_generation = source.generation;
    } else if (source.kind == ENTITY_KIND_STATION_MODULE) {
        binding.kind = TRACTOR_SOURCE_STATION_MODULE;
        binding.source_index = source.index;
        binding.source_part = source.part;
        binding.source_generation = source.generation;
    }
    return binding;
}

static void world_tow_project_target_binding(world_t *w,
                                             entity_ref_t target,
                                             tractor_binding_t binding) {
    if (!w) return;
    switch ((entity_kind_t)target.kind) {
    case ENTITY_KIND_ASTEROID:
        if (target.index >= 0 && target.index < MAX_ASTEROIDS)
            w->asteroids[target.index].tractor = binding;
        break;
    case ENTITY_KIND_CARGO_POD:
        if (target.index >= 0 && target.index < MAX_CARGO_PODS)
            w->cargo_pods[target.index].tractor = binding;
        break;
    case ENTITY_KIND_SCAFFOLD:
        if (target.index >= 0 && target.index < MAX_SCAFFOLDS)
            w->scaffolds[target.index].tractor = binding;
        break;
    default:
        break;
    }
}

static void world_tow_rebuild_projections(world_t *w);
static bool world_tow_source_is_live(const world_t *w, entity_ref_t source);

tow_link_t *world_tow_link_for_target(world_t *w, entity_ref_t target) {
    if (!w || entity_ref_is_none(target)) return NULL;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        tow_link_t *link = &w->tow_links[i];
        if (link->active && entity_ref_equal(link->target, target)) return link;
    }
    return NULL;
}

const tow_link_t *world_tow_link_for_target_const(const world_t *w,
                                                  entity_ref_t target) {
    return world_tow_link_for_target((world_t *)w, target);
}

bool world_tow_link_canonical_before(const tow_link_t *a,
                                     const tow_link_t *b) {
    if (!a || !b) return a != NULL;
    if (a->source.kind != b->source.kind)
        return a->source.kind < b->source.kind;
    if (a->source.index != b->source.index)
        return a->source.index < b->source.index;
    if (a->source.part != b->source.part)
        return a->source.part < b->source.part;
    if (a->source.generation != b->source.generation)
        return a->source.generation < b->source.generation;
    if (a->profile != b->profile) return a->profile < b->profile;
    if (a->slot != b->slot) return a->slot < b->slot;
    if (a->target.kind != b->target.kind)
        return a->target.kind < b->target.kind;
    if (a->target.index != b->target.index)
        return a->target.index < b->target.index;
    if (a->target.part != b->target.part)
        return a->target.part < b->target.part;
    if (a->target.generation != b->target.generation)
        return a->target.generation < b->target.generation;
    return a->state < b->state;
}

int world_tow_collect_links_canonical(
    const world_t *w, const tow_link_t **out, int cap) {
    if (!w || cap < 0) return 0;
    int count = 0;
    int stored = 0;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        const tow_link_t *link = &w->tow_links[i];
        if (!link->active) continue;
        if (out && cap > 0) {
            int insert = stored;
            while (insert > 0 &&
                   !world_tow_link_canonical_before(
                       out[insert - 1], link)) {
                insert--;
            }
            if (insert < cap) {
                int last = stored < cap ? stored : cap - 1;
                for (int j = last; j > insert; j--)
                    out[j] = out[j - 1];
                out[insert] = link;
                if (stored < cap) stored++;
            }
        }
        count++;
    }
    return count;
}

int world_tow_collect_targets(const world_t *w, entity_ref_t source,
                              tow_profile_t profile, entity_ref_t *out,
                              int cap) {
    if (!w || entity_ref_is_none(source) || cap < 0) return 0;
    const tow_link_t *ordered[MAX_TOW_LINKS];
    int ordered_count = world_tow_collect_links_canonical(
        w, ordered, MAX_TOW_LINKS);
    int count = 0;
    for (int i = 0; i < ordered_count; i++) {
        const tow_link_t *link = ordered[i];
        if (!link->active || !entity_ref_equal(link->source, source)) continue;
        if (profile != TOW_PROFILE_NONE && link->profile != (uint8_t)profile)
            continue;
        if (out && count < cap) out[count] = link->target;
        count++;
    }
    return count;
}

int world_tow_link_count_for_source(const world_t *w, entity_ref_t source,
                                    tow_profile_t profile) {
    return world_tow_collect_targets(w, source, profile, NULL, 0);
}

static bool world_tow_link_capacity_allows(const world_t *w,
                                           entity_ref_t source,
                                           tow_profile_t profile,
                                           const tow_link_t *replaced) {
    if (source.kind == ENTITY_KIND_STATION_MODULE)
        return profile == TOW_PROFILE_MODULE_POD;
    if (source.kind != ENTITY_KIND_SHIP) return false;
    const ship_t *ship = world_ship_resolve_const(w, source);
    if (!ship) return false;

    int fragments = 0;
    int pods = 0;
    int scaffolds = 0;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        const tow_link_t *link = &w->tow_links[i];
        if (!link->active || link == replaced ||
            !entity_ref_equal(link->source, source)) continue;
        switch ((tow_profile_t)link->profile) {
        case TOW_PROFILE_SHIP_FRAGMENT: fragments++; break;
        case TOW_PROFILE_SHIP_POD:      pods++; break;
        case TOW_PROFILE_SHIP_SCAFFOLD: scaffolds++; break;
        default: break;
        }
    }
    if (profile != TOW_PROFILE_SHIP_FRAGMENT &&
        profile != TOW_PROFILE_SHIP_POD &&
        profile != TOW_PROFILE_SHIP_SCAFFOLD) return false;
    if (source.index >= WORLD_NPC_SHIP_BASE) {
        if (profile != TOW_PROFILE_SHIP_FRAGMENT &&
            profile != TOW_PROFILE_SHIP_SCAFFOLD) return false;
        return fragments + scaffolds < 1;
    }
    if (profile == TOW_PROFILE_SHIP_SCAFFOLD) return scaffolds < 1;
    if (profile == TOW_PROFILE_SHIP_FRAGMENT && fragments >= 10) return false;
    if (profile == TOW_PROFILE_SHIP_POD && pods >= 10) return false;
    return fragments + pods < ship_tow_body_capacity(ship);
}

static uint32_t world_tow_next_revision(world_t *w) {
    if (!w) return 0;
    w->tow_revision++;
    if (w->tow_revision == 0) w->tow_revision++;
    w->tow_revision_tick = w->tick;
    return w->tow_revision;
}

static void world_tow_link_retire(world_t *w, tow_link_t *link) {
    if (!w || !link || !link->active) return;
    (void)world_tow_next_revision(w);
    memset(link, 0, sizeof(*link));
}

static void world_tow_link_set_slot(world_t *w, tow_link_t *link,
                                    uint8_t slot) {
    if (!w || !link || link->slot == slot) return;
    link->slot = slot;
    link->revision = world_tow_next_revision(w);
}

static bool world_tow_link_store(world_t *w, entity_ref_t source,
                                 entity_ref_t target, tow_profile_t profile,
                                 int slot, tow_link_state_t state) {
    if (!w || !world_tow_source_is_live(w, source) ||
        !world_entity_ref_is_live(w, target) || profile <= TOW_PROFILE_NONE ||
        profile > TOW_PROFILE_MODULE_POD || slot < 0 || slot > UINT8_MAX ||
        state <= TOW_LINK_INACTIVE || state > TOW_LINK_RELEASING) {
        return false;
    }
    tow_link_t *link = world_tow_link_for_target(w, target);
    if (!world_tow_link_capacity_allows(w, source, profile, link)) return false;
    if (!link) {
        for (int i = 0; i < MAX_TOW_LINKS; i++) {
            if (!w->tow_links[i].active) {
                link = &w->tow_links[i];
                break;
            }
        }
    }
    if (!link) return false;
    bool same_attachment = link->active &&
        entity_ref_equal(link->source, source) &&
        entity_ref_equal(link->target, target);
    if (same_attachment && link->profile == (uint8_t)profile &&
        link->slot == (uint8_t)slot && link->state == (uint8_t)state) {
        return true;
    }
    uint32_t attached_tick =
        same_attachment ? link->attached_tick : w->tick;
    uint32_t revision = world_tow_next_revision(w);
    *link = (tow_link_t){
        .active = true,
        .source = source,
        .target = target,
        .profile = (uint8_t)profile,
        .slot = (uint8_t)slot,
        .state = (uint8_t)state,
        .attached_tick = attached_tick,
        .revision = revision,
    };
    return true;
}

static bool world_tow_link_set_unchecked(
    world_t *w, entity_ref_t source, entity_ref_t target,
    tow_profile_t profile, int slot, tow_link_state_t state) {
    if (!world_tow_link_store(w, source, target, profile, slot, state))
        return false;
    world_tow_rebuild_projections(w);
    const tow_link_t *stored = world_tow_link_for_target_const(w, target);
    return stored && entity_ref_equal(stored->source, source) &&
           stored->profile == (uint8_t)profile;
}

static int world_player_slot_from_ship_ref(entity_ref_t source) {
    if (source.kind != ENTITY_KIND_SHIP ||
        source.index < WORLD_PLAYER_SHIP_BASE ||
        source.index >= WORLD_NPC_SHIP_BASE) {
        return -1;
    }
    return source.index - WORLD_PLAYER_SHIP_BASE;
}

bool world_tow_link_set(world_t *w, entity_ref_t source,
                        entity_ref_t target, tow_profile_t profile,
                        int slot, tow_link_state_t state) {
    /*
     * Cargo-pod player and module relations have durable ownership semantics.
     * Route even generic relationship callers through those boundaries so a
     * raw link can never become a second ownership authority.
     */
    if (target.kind == ENTITY_KIND_CARGO_POD &&
        profile == TOW_PROFILE_SHIP_POD) {
        int player_idx = world_player_slot_from_ship_ref(source);
        if (player_idx < 0) {
            return false;
        }
        if (state == TOW_LINK_HELD) {
            return world_cargo_pod_set_player_tractor(
                w, target.index, player_idx);
        }
        const tow_link_t *existing =
            world_tow_link_for_target_const(w, target);
        if (!existing ||
            !entity_ref_equal(existing->source, source) ||
            existing->profile != TOW_PROFILE_SHIP_POD) {
            return false;
        }
        return world_tow_link_set_unchecked(
            w, source, target, profile, slot, state);
    }
    if (target.kind == ENTITY_KIND_CARGO_POD &&
        profile == TOW_PROFILE_MODULE_POD) {
        if (source.kind != ENTITY_KIND_STATION_MODULE ||
            state != TOW_LINK_HELD) {
            return false;
        }
        return world_cargo_pod_set_module_tractor(
            w, target.index, source.index, source.part);
    }
    return world_tow_link_set_unchecked(
        w, source, target, profile, slot, state);
}

bool world_tow_link_clear_target(world_t *w, entity_ref_t target) {
    if (!w || entity_ref_is_none(target)) return false;
    tow_link_t *link = world_tow_link_for_target(w, target);
    bool found = link != NULL;
    bool clears_current_cargo_owner = false;
    if (found &&
        target.kind == ENTITY_KIND_CARGO_POD &&
        target.index >= 0 &&
        target.index < MAX_CARGO_PODS) {
        entity_ref_t current =
            world_entity_ref_for_slot(
                w, ENTITY_KIND_CARGO_POD,
                target.index, -1);
        clears_current_cargo_owner =
            !entity_ref_is_none(current) &&
            entity_ref_equal(current, target);
    }
    world_tow_link_retire(w, link);
    world_tow_rebuild_projections(w);
    if (clears_current_cargo_owner) {
        cargo_pod_t *pod = &w->cargo_pods[target.index];
        if (pod->tow_owner_quarantine_record_id == 0)
            pod->tow_owner_principal =
                actor_principal_none();
    }
    return found;
}

void world_tow_links_clear_source(world_t *w, entity_ref_t source) {
    if (!w || entity_ref_is_none(source)) return;
    bool cleared = false;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        tow_link_t *link = &w->tow_links[i];
        if (link->active && entity_ref_equal(link->source, source)) {
            world_tow_link_retire(w, link);
            cleared = true;
        }
    }
    if (cleared) world_tow_rebuild_projections(w);
}

static void world_tow_links_clear_target_slot(world_t *w,
                                              entity_kind_t kind,
                                              int index,
                                              int part) {
    if (!w) return;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        tow_link_t *link = &w->tow_links[i];
        if (link->active && link->target.kind == (uint8_t)kind &&
            link->target.index == index && link->target.part == part) {
            world_tow_link_retire(w, link);
        }
    }
    world_tow_rebuild_projections(w);
}

bool world_asteroid_set_player_tractor(world_t *w, int asteroid_idx,
                                       int player_idx) {
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS) return false;
    if (world_ship_birth_fragment_reserved(w, asteroid_idx)) return false;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
    return world_tow_link_set(
        w, w->players[player_idx].ship_ref, target,
        TOW_PROFILE_SHIP_FRAGMENT, 0, TOW_LINK_HELD);
}

bool world_asteroid_set_npc_tractor(world_t *w, int asteroid_idx,
                                    int npc_idx) {
    if (!w || npc_idx < 0 || npc_idx >= MAX_NPC_SHIPS) return false;
    if (world_ship_birth_fragment_reserved(w, asteroid_idx)) return false;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
    return world_tow_link_set(
        w, w->npc_ships[npc_idx].ship_ref, target,
        TOW_PROFILE_SHIP_FRAGMENT, 0, TOW_LINK_HELD);
}

void world_asteroid_clear_tractor(world_t *w, int asteroid_idx) {
    if (!w || asteroid_idx < 0 || asteroid_idx >= MAX_ASTEROIDS) return;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
    if (entity_ref_is_none(target)) {
        world_tow_links_clear_target_slot(
            w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
        asteroid_clear_tractor(&w->asteroids[asteroid_idx]);
        return;
    }
    (void)world_tow_link_clear_target(w, target);
}

bool world_cargo_pod_set_player_tractor(world_t *w, int pod_idx,
                                        int player_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS ||
        player_idx < 0 || player_idx >= MAX_PLAYERS) {
        return false;
    }
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active ||
        pod->tow_owner_quarantine_record_id != 0 ||
        !actor_principal_is_canonical(
            &pod->tow_owner_principal)) {
        return false;
    }

    server_player_t *sp = &w->players[player_idx];
    actor_principal_t player = actor_principal_none();
    bool verified =
        actor_principal_from_verified_player(sp, &player);
    if (verified) {
        actor_resolution_result_t resolved =
            world_resolve_player_principal(w, &player);
        if ((resolved.state != ACTOR_RESOLUTION_ONLINE &&
             resolved.state != ACTOR_RESOLUTION_GRACE) ||
            resolved.slot != player_idx) {
            return false;
        }
    }

    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    if (entity_ref_is_none(target)) return false;
    const tow_link_t *existing =
        world_tow_link_for_target_const(w, target);
    actor_principal_t owner_before =
        pod->tow_owner_principal;

    switch ((actor_principal_kind_t)
                pod->tow_owner_principal.kind) {
    case ACTOR_PRINCIPAL_NONE:
        pod->tow_owner_principal = verified
            ? player : actor_principal_unattributed();
        break;
    case ACTOR_PRINCIPAL_UNATTRIBUTED:
        /*
         * Anonymous custody is live-session-only. It may be upgraded by the
         * same live holder after proof finalization, but a loaded or detached
         * UNATTRIBUTED row is never claimable by a new slot occupant.
         */
        if (!existing ||
            !entity_ref_equal(
                existing->source, sp->ship_ref) ||
            existing->profile != TOW_PROFILE_SHIP_POD) {
            return false;
        }
        if (verified) pod->tow_owner_principal = player;
        break;
    case ACTOR_PRINCIPAL_PLAYER:
        if (!verified ||
            !actor_principal_equal(
                &pod->tow_owner_principal, &player)) {
            return false;
        }
        break;
    default:
        return false;
    }

    if (!world_tow_link_set_unchecked(
            w, sp->ship_ref, target,
            TOW_PROFILE_SHIP_POD, 0, TOW_LINK_HELD)) {
        pod->tow_owner_principal = owner_before;
        return false;
    }
    return true;
}

bool world_cargo_pod_set_module_tractor(world_t *w, int pod_idx,
                                        int station_idx, int module_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) return false;
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active ||
        pod->tow_owner_quarantine_record_id != 0 ||
        pod->tow_owner_principal.kind != ACTOR_PRINCIPAL_NONE ||
        !actor_principal_is_canonical(
            &pod->tow_owner_principal)) {
        return false;
    }
    entity_ref_t source = world_entity_ref_for_slot(
        w, ENTITY_KIND_STATION_MODULE, station_idx, module_idx);
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    return world_tow_link_set_unchecked(
        w, source, target, TOW_PROFILE_MODULE_POD, 0, TOW_LINK_HELD);
}

void world_cargo_pod_clear_tractor(world_t *w, int pod_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) return;
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    if (entity_ref_is_none(target)) {
        world_tow_links_clear_target_slot(
            w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
        cargo_pod_clear_tractor(pod);
    } else {
        (void)world_tow_link_clear_target(w, target);
    }
    if (pod->tow_owner_quarantine_record_id == 0)
        pod->tow_owner_principal = actor_principal_none();
}

void world_cargo_pod_clear_module_tractor(world_t *w, int pod_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS ||
        !cargo_pod_has_module_tractor(&w->cargo_pods[pod_idx])) return;
    world_cargo_pod_clear_tractor(w, pod_idx);
}

static bool cargo_pod_player_projection_authorized(
    const world_t *w, const cargo_pod_t *pod, int player_idx) {
    if (!w || !pod || player_idx < 0 ||
        player_idx >= MAX_PLAYERS ||
        pod->tow_owner_quarantine_record_id != 0 ||
        !actor_principal_is_canonical(
            &pod->tow_owner_principal)) {
        return false;
    }
    if (pod->tow_owner_principal.kind ==
        ACTOR_PRINCIPAL_UNATTRIBUTED) {
        return true;
    }
    if (pod->tow_owner_principal.kind !=
        ACTOR_PRINCIPAL_PLAYER) {
        return false;
    }
    actor_principal_t player = actor_principal_none();
    if (!actor_principal_from_verified_player(
            &w->players[player_idx], &player) ||
        !actor_principal_equal(
            &pod->tow_owner_principal, &player)) {
        return false;
    }
    actor_resolution_result_t resolved =
        world_resolve_player_principal(w, &player);
    return (resolved.state == ACTOR_RESOLUTION_ONLINE ||
            resolved.state == ACTOR_RESOLUTION_GRACE) &&
           resolved.slot == player_idx;
}

bool world_scaffold_set_player_tractor(world_t *w, int scaffold_idx,
                                       int player_idx) {
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS) return false;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_SCAFFOLD, scaffold_idx, -1);
    return world_tow_link_set(
        w, w->players[player_idx].ship_ref, target,
        TOW_PROFILE_SHIP_SCAFFOLD, 0, TOW_LINK_HELD);
}

bool world_scaffold_set_npc_tractor(world_t *w, int scaffold_idx,
                                    int npc_idx) {
    if (!w || npc_idx < 0 || npc_idx >= MAX_NPC_SHIPS) return false;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_SCAFFOLD, scaffold_idx, -1);
    return world_tow_link_set(
        w, w->npc_ships[npc_idx].ship_ref, target,
        TOW_PROFILE_SHIP_SCAFFOLD, 0, TOW_LINK_HELD);
}

void world_scaffold_clear_tractor(world_t *w, int scaffold_idx) {
    if (!w || scaffold_idx < 0 || scaffold_idx >= MAX_SCAFFOLDS) return;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_SCAFFOLD, scaffold_idx, -1);
    if (entity_ref_is_none(target)) {
        world_tow_links_clear_target_slot(
            w, ENTITY_KIND_SCAFFOLD, scaffold_idx, -1);
        scaffold_clear_tractor(&w->scaffolds[scaffold_idx]);
        return;
    }
    (void)world_tow_link_clear_target(w, target);
}

static bool world_ship_slot_activate(world_t *w, int ship_slot) {
    if (!w || ship_slot < 0 || ship_slot >= WORLD_SHIP_CAP) return false;
    ship_slot_t *slot = &w->ships[ship_slot];
    if (slot->active) return true;
    uint16_t generation = ship_slot_next_generation(slot->generation);
    ship_reset(&slot->component);
    if (!ship_manifest_bootstrap(&slot->component)) return false;
    slot->generation = generation;
    slot->active = true;
    return true;
}

static void world_ship_slot_release(world_t *w, int ship_slot) {
    if (!w || ship_slot < 0 || ship_slot >= WORLD_SHIP_CAP) return;
    ship_slot_t *slot = &w->ships[ship_slot];
    if (slot->active)
        world_tow_links_clear_source(w, world_ship_ref_for_slot(w, ship_slot));
    ship_reset(&slot->component);
    slot->active = false;
}

bool world_player_ship_slot_activate(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return false;
    int ship_slot = WORLD_PLAYER_SHIP_BASE + player_slot;
    if (!world_ship_slot_activate(w, ship_slot)) return false;
    server_player_t *sp = &w->players[player_slot];
    sp->ship_ref = world_ship_ref_for_slot(w, ship_slot);
    sp->ship = world_ship_resolve(w, sp->ship_ref);
    return sp->ship != NULL;
}

bool world_npc_ship_slot_activate(world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return false;
    int ship_slot = WORLD_NPC_SHIP_BASE + npc_slot;
    if (!world_ship_slot_activate(w, ship_slot)) return false;
    npc_ship_t *npc = &w->npc_ships[npc_slot];
    npc->ship_ref = world_ship_ref_for_slot(w, ship_slot);
    npc->ship = world_ship_resolve(w, npc->ship_ref);
    return npc->ship != NULL;
}

void world_player_ship_slot_release(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return;
    world_character_unbind_player(w, player_slot);
    world_ship_slot_release(w, WORLD_PLAYER_SHIP_BASE + player_slot);
    w->players[player_slot].ship_ref = entity_ref_none();
    w->players[player_slot].ship = NULL;
}

void world_npc_ship_slot_release(world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return;
    int character_slot = MAX_PLAYERS + npc_slot;
    if (w->characters[character_slot].actor_slot == npc_slot)
        memset(&w->characters[character_slot], 0,
               sizeof(w->characters[character_slot]));
    world_ship_slot_release(w, WORLD_NPC_SHIP_BASE + npc_slot);
    w->npc_ships[npc_slot].ship_ref = entity_ref_none();
    w->npc_ships[npc_slot].ship = NULL;
}

ship_t *world_player_ship_for(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return NULL;
    server_player_t *sp = &w->players[player_slot];
    ship_t *ship = world_ship_resolve(w, sp->ship_ref);
    sp->ship = ship;
    return ship;
}

const ship_t *world_player_ship_for_const(const world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return NULL;
    return world_ship_resolve_const(w, w->players[player_slot].ship_ref);
}

ship_t *world_npc_ship_for(world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return NULL;
    npc_ship_t *npc = &w->npc_ships[npc_slot];
    if (!npc->active) return NULL;
    ship_t *ship = world_ship_resolve(w, npc->ship_ref);
    npc->ship = ship;
    return ship;
}

const ship_t *world_npc_ship_for_const(const world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return NULL;
    if (!w->npc_ships[npc_slot].active) return NULL;
    return world_ship_resolve_const(w, w->npc_ships[npc_slot].ship_ref);
}

bool world_character_bind_player(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return false;
    entity_ref_t ship_ref = w->players[player_slot].ship_ref;
    if (!world_ship_resolve(w, ship_ref)) return false;
    character_t *character = &w->characters[player_slot];
    *character = (character_t){
        .active = true,
        .kind = CHARACTER_KIND_PLAYER,
        .actor_slot = player_slot,
        .ship_ref = ship_ref,
    };
    return true;
}

void world_character_unbind_player(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return;
    character_t *character = &w->characters[player_slot];
    if (character->kind == CHARACTER_KIND_PLAYER &&
        character->actor_slot == player_slot) {
        memset(character, 0, sizeof(*character));
    }
}

void world_rebind_ship_controllers(world_t *w) {
    if (!w) return;
    for (int p = 0; p < MAX_PLAYERS; p++) {
        w->players[p].ship = world_ship_resolve(w, w->players[p].ship_ref);
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        w->npc_ships[n].ship =
            world_ship_resolve(w, w->npc_ships[n].ship_ref);
    }
    for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
        ship_asset_t *asset = &w->ship_assets[a];
        if (!asset->active) {
            asset->ship = NULL;
        } else if (asset->status == SHIP_ASSET_STATUS_ASSIGNED) {
            asset->ship = world_ship_resolve(w, asset->live_ship_ref);
        } else {
            asset->ship = &asset->stored_ship;
        }
    }
}

bool world_ship_cached_views_valid(const world_t *w) {
    if (!w) return false;
    for (int p = 0; p < MAX_PLAYERS; p++) {
        const ship_t *resolved = world_ship_resolve_const(
            w, w->players[p].ship_ref);
        if (w->players[p].ship != resolved) return false;
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        const ship_t *resolved = world_ship_resolve_const(
            w, w->npc_ships[n].ship_ref);
        if (w->npc_ships[n].ship != resolved) return false;
    }
    for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
        const ship_asset_t *asset = &w->ship_assets[a];
        const ship_t *expected = NULL;
        if (asset->active && asset->status == SHIP_ASSET_STATUS_ASSIGNED)
            expected = world_ship_resolve_const(w, asset->live_ship_ref);
        else if (asset->active)
            expected = &asset->stored_ship;
        if (asset->ship != expected) return false;
    }
    return true;
}

static int player_slot_for_ptr(const world_t *w, const server_player_t *sp) {
    if (!w || !sp) return -1;
    if (sp < &w->players[0] || sp >= &w->players[MAX_PLAYERS]) return -1;
    return (int)(sp - &w->players[0]);
}

static void ship_asset_init_ship(ship_t *ship, hull_class_t hull_class) {
    if (!ship) return;
    ship_cleanup(ship);
    memset(ship, 0, sizeof(*ship));
    (void)ship_manifest_bootstrap(ship);
    ship->hull_class = ((unsigned)hull_class < HULL_CLASS_COUNT)
        ? hull_class
        : HULL_CLASS_MINER;
    ship->hull = hull_max_for_class(ship->hull_class);
    ship->angle = PI_F * 0.5f;
    ship->comm_range = 1500.0f;
    memset(ship->towed_fragments, -1, sizeof(ship->towed_fragments));
    memset(ship->towed_pods, -1, sizeof(ship->towed_pods));
    ship->towed_scaffold = -1;
}

ship_asset_t *world_ship_asset_by_id(world_t *w, uint32_t asset_id) {
    if (!w || asset_id == SHIP_ASSET_ID_NONE) return NULL;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (asset->active && asset->asset_id == asset_id) return asset;
    }
    return NULL;
}

const ship_asset_t *world_ship_asset_by_id_const(const world_t *w, uint32_t asset_id) {
    if (!w || asset_id == SHIP_ASSET_ID_NONE) return NULL;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        const ship_asset_t *asset = &w->ship_assets[i];
        if (asset->active && asset->asset_id == asset_id) return asset;
    }
    return NULL;
}

ship_t *world_ship_asset_state(world_t *w, ship_asset_t *asset) {
    if (!w || !asset || !asset->active) return NULL;
    if (asset->status == SHIP_ASSET_STATUS_ASSIGNED) {
        asset->ship = world_ship_resolve(w, asset->live_ship_ref);
        return asset->ship;
    }
    asset->ship = &asset->stored_ship;
    return asset->ship;
}

const ship_t *world_ship_asset_state_const(const world_t *w,
                                            const ship_asset_t *asset) {
    if (!w || !asset || !asset->active) return NULL;
    if (asset->status == SHIP_ASSET_STATUS_ASSIGNED) {
        return world_ship_resolve_const(w, asset->live_ship_ref);
    }
    return &asset->stored_ship;
}

static ship_asset_t *world_ship_asset_free_slot(world_t *w) {
    if (!w) return NULL;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        if (!w->ship_assets[i].active) return &w->ship_assets[i];
    }
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (asset->provenance == SHIP_ASSET_PROVENANCE_FLY_PURCHASE ||
            !asset->destroyed ||
            asset->status != SHIP_ASSET_STATUS_DESTROYED ||
            asset->operator_kind != SHIP_ASSET_OPERATOR_NONE) {
            continue;
        }
        bool referenced = false;
        for (int p = 0; p < MAX_PLAYERS; p++) {
            if (w->players[p].ship_asset_id == asset->asset_id) {
                referenced = true;
                break;
            }
        }
        for (int n = 0; !referenced && n < MAX_NPC_SHIPS; n++) {
            if (w->npc_ships[n].active &&
                w->npc_ships[n].ship_asset_id == asset->asset_id) {
                referenced = true;
                break;
            }
        }
        if (!referenced) return asset;
    }
    return NULL;
}

static uint32_t world_ship_asset_next_id(world_t *w) {
    if (!w) return SHIP_ASSET_ID_NONE;
    if (w->next_ship_asset_id == SHIP_ASSET_ID_NONE)
        w->next_ship_asset_id = 1;
    uint32_t id = w->next_ship_asset_id++;
    if (w->next_ship_asset_id == SHIP_ASSET_ID_NONE)
        w->next_ship_asset_id = 1;
    return id;
}

ship_asset_t *world_ship_asset_mint(
    world_t *w,
    hull_class_t hull_class,
    const actor_principal_t *owner_principal,
    int custody_station,
    ship_asset_provenance_t provenance,
    bool loaner,
    int build_station) {
    if (!w || !actor_principal_is_canonical(owner_principal) ||
        (owner_principal->kind != ACTOR_PRINCIPAL_PLAYER &&
         owner_principal->kind != ACTOR_PRINCIPAL_STATION) ||
        (loaner &&
         owner_principal->kind != ACTOR_PRINCIPAL_STATION)) {
        return NULL;
    }
    ship_asset_t *asset = world_ship_asset_free_slot(w);
    if (!asset) return NULL;
    ship_cleanup(&asset->stored_ship);
    memset(asset, 0, sizeof(*asset));
    asset->active = true;
    asset->asset_id = world_ship_asset_next_id(w);
    asset->hull_class = ((unsigned)hull_class < HULL_CLASS_COUNT)
        ? hull_class
        : HULL_CLASS_MINER;
    asset->owner_principal = *owner_principal;
    asset->status = SHIP_ASSET_STATUS_STORED;
    asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
    asset->operator_slot = -1;
    asset->custody_station = (int16_t)custody_station;
    asset->build_station = (int16_t)build_station;
    asset->provenance = (uint8_t)provenance;
    asset->loaner = loaner;
    asset->destroyed = false;
    asset->live_ship_ref = entity_ref_none();
    ship_asset_init_ship(&asset->stored_ship, asset->hull_class);
    asset->ship = &asset->stored_ship;
    world_refresh_station_hull_inventories(w);
    return asset;
}

static bool ship_asset_copy_ship(ship_t *dst, const ship_t *src) {
    if (!dst || !src) return false;
    if (src->manifest.units || src->receipts_opaque)
        return ship_copy(dst, src);
    ship_cleanup(dst);
    *dst = *src;
    dst->manifest = (manifest_t){0};
    dst->receipts_opaque = NULL;
    return ship_manifest_bootstrap(dst);
}

int world_station_stored_hull_count(const world_t *w, int station_idx,
                                    hull_class_t hull_class) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return 0;
    int count = 0;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        const ship_asset_t *asset = &w->ship_assets[i];
        if (!asset->active || asset->destroyed) continue;
        if (asset->owner_principal.kind == ACTOR_PRINCIPAL_NONE ||
            !actor_principal_is_canonical(&asset->owner_principal)) {
            continue;
        }
        if (asset->status != SHIP_ASSET_STATUS_STORED) continue;
        if (asset->custody_station != station_idx) continue;
        if ((unsigned)hull_class < HULL_CLASS_COUNT &&
            asset->hull_class != hull_class) continue;
        count++;
    }
    return count;
}

void world_refresh_station_hull_inventories(world_t *w) {
    if (!w) return;
    for (int s = 0; s < MAX_STATIONS; s++)
        memset(w->stations[s].stored_hull_count, 0,
               sizeof(w->stations[s].stored_hull_count));

    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        const ship_asset_t *asset = &w->ship_assets[i];
        if (!asset->active || asset->destroyed) continue;
        if (asset->owner_principal.kind == ACTOR_PRINCIPAL_NONE ||
            !actor_principal_is_canonical(&asset->owner_principal)) {
            continue;
        }
        if (asset->status != SHIP_ASSET_STATUS_STORED) continue;
        if ((unsigned)asset->hull_class >= HULL_CLASS_COUNT) continue;
        int station_idx = asset->custody_station;
        if (station_idx < 0 || station_idx >= MAX_STATIONS) continue;
        if (!station_exists(&w->stations[station_idx])) continue;
        uint8_t *count =
            &w->stations[station_idx].stored_hull_count[asset->hull_class];
        if (*count < UINT8_MAX) (*count)++;
    }
}

void world_refresh_station_physical_inventories(world_t *w) {
    if (!w) return;
    for (int s = 0; s < MAX_STATIONS; s++) {
        memset(w->stations[s]._physical_inventory_cache, 0,
               sizeof(w->stations[s]._physical_inventory_cache));
        w->stations[s]._physical_frame_shell_cache = 0.0f;
    }

    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        int station_idx = cargo_pod_custody_station(pod);
        if (station_idx < 0 || station_idx >= MAX_STATIONS ||
            !station_exists(&w->stations[station_idx]) ||
            !cargo_pod_custody_charge_anchor_valid(pod) ||
            !cargo_pod_has_exact_manifest(pod, pod->commodity)) {
            continue;
        }
        station_t *station = &w->stations[station_idx];
        station->_physical_inventory_cache[pod->commodity] +=
            (float)pod->manifest_count;
        if (pod->has_shell_frame &&
            (commodity_t)pod->shell_frame.commodity == COMMODITY_FRAME) {
            station->_physical_inventory_cache[COMMODITY_FRAME] += 1.0f;
            station->_physical_frame_shell_cache += 1.0f;
        }
    }
}

bool world_player_release_ship_asset(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return false;
    server_player_t *sp = &w->players[player_slot];
    bool released = false;
    ship_asset_t *asset = world_ship_asset_by_id(w, sp->ship_asset_id);
    if (asset && !asset->destroyed &&
        asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
        asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
        asset->operator_slot == player_slot) {
        if (!sp->ship || !ship_asset_copy_ship(&asset->stored_ship, sp->ship))
            return false;
        asset->status = SHIP_ASSET_STATUS_STORED;
        asset->live_ship_ref = entity_ref_none();
        asset->ship = &asset->stored_ship;
        asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
        asset->operator_slot = -1;
        int custody = sp->docked ? sp->current_station : sp->nearby_station;
        if (custody >= 0 && custody < MAX_STATIONS &&
            station_exists(&w->stations[custody])) {
            asset->custody_station = (int16_t)custody;
        }
        released = true;
    }
    sp->ship_asset_id = SHIP_ASSET_ID_NONE;
    world_refresh_station_hull_inventories(w);
    return released;
}

bool world_rebind_player_slot_refs(world_t *w,
                                   int dst_slot,
                                   int src_slot) {
    if (!w || dst_slot < 0 || dst_slot >= MAX_PLAYERS ||
        src_slot < 0 || src_slot >= MAX_PLAYERS ||
        dst_slot == src_slot) {
        return false;
    }
    /*
     * Only compatibility projections follow a live slot transfer. Durable
     * contract/shipment principals are pubkey/NPC-identity keyed and are
     * deliberately untouched.
     */
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (contract_ownership_matches_player(
                &w->contracts[i], w, src_slot)) {
            w->contracts[i].claimed_by = (int8_t)dst_slot;
        } else {
            contract_ownership_refresh_projection(
                w, &w->contracts[i]);
        }
    }
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        if (delivery_ownership_matches_player(
                &w->delivery_shipments[i], w, src_slot)) {
            w->delivery_shipments[i].debtor_player =
                (uint8_t)dst_slot;
        } else {
            delivery_ownership_refresh_projection(
                w, &w->delivery_shipments[i]);
        }
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (st->planned_owner == (int8_t)src_slot)
            st->planned_owner = (int8_t)dst_slot;

        int pending_scaffolds = st->pending_scaffold_count;
        if (pending_scaffolds < 0) pending_scaffolds = 0;
        if (pending_scaffolds > 4) pending_scaffolds = 4;
        for (int i = 0; i < pending_scaffolds; i++) {
            if (st->pending_scaffolds[i].owner ==
                (int8_t)src_slot) {
                st->pending_scaffolds[i].owner =
                    (int8_t)dst_slot;
            }
        }

        int placement_plans = st->placement_plan_count;
        if (placement_plans < 0) placement_plans = 0;
        if (placement_plans > 8) placement_plans = 8;
        for (int i = 0; i < placement_plans; i++) {
            if (st->placement_plans[i].owner ==
                (int8_t)src_slot) {
                st->placement_plans[i].owner =
                    (int8_t)dst_slot;
            }
        }
    }
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        if (w->scaffolds[i].active &&
            w->scaffolds[i].owner == src_slot) {
            w->scaffolds[i].owner = dst_slot;
        }
    }
    return true;
}

bool world_player_transfer_ship_state(world_t *w, int dst_slot, int src_slot) {
    if (!w || dst_slot < 0 || dst_slot >= MAX_PLAYERS ||
        src_slot < 0 || src_slot >= MAX_PLAYERS || dst_slot == src_slot) {
        return false;
    }
    server_player_t *dst = &w->players[dst_slot];
    server_player_t *src = &w->players[src_slot];
    if (src->ship_asset_id == SHIP_ASSET_ID_NONE) return false;
    ship_asset_t *asset = world_ship_asset_by_id(w, src->ship_asset_id);
    if (!asset || asset->destroyed ||
        asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
        asset->operator_kind != SHIP_ASSET_OPERATOR_PLAYER ||
        asset->operator_slot != src_slot) {
        return false;
    }

    if (!src->ship || !world_player_ship_slot_activate(w, dst_slot)) return false;
    ship_t copied = {0};
    if (!ship_copy(&copied, src->ship)) return false;
    character_t prior_dst_character = w->characters[dst_slot];
    if (!world_character_bind_player(w, dst_slot)) {
        ship_cleanup(&copied);
        return false;
    }

    uint32_t src_asset_id = src->ship_asset_id;
    if (dst->ship_asset_id != SHIP_ASSET_ID_NONE &&
        dst->ship_asset_id != src_asset_id) {
        ship_asset_t *dst_asset =
            world_ship_asset_by_id(w, dst->ship_asset_id);
        if (!dst_asset || dst_asset->destroyed ||
            dst_asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
            dst_asset->operator_kind !=
                SHIP_ASSET_OPERATOR_PLAYER ||
            dst_asset->operator_slot != dst_slot ||
            !world_player_release_ship_asset(w, dst_slot)) {
            w->characters[dst_slot] = prior_dst_character;
            ship_cleanup(&copied);
            return false;
        }
    }

    entity_ref_t src_ship_ref = src->ship_ref;
    entity_ref_t dst_ship_ref = dst->ship_ref;
    ship_cleanup(dst->ship);
    *dst->ship = copied;
    dst->ship_asset_id = src_asset_id;
    dst->current_station = src->current_station;
    dst->nearby_station = src->nearby_station;
    dst->docked = src->docked;
    if (dst->connection && src->connection)
        dst->connection->resume_deadline_ms = src->connection->resume_deadline_ms;
    dst->in_dock_range = src->in_dock_range;
    dst->docking_approach = src->docking_approach;
    dst->dock_berth = src->dock_berth;
    /* Resume server-owned live-control state, while the subsequent
     * transient-input clear deliberately drops transport-owned movement,
     * beam, scan, and pending input receipts. */
    dst->autopilot_mode = src->autopilot_mode;
    dst->autopilot_target = src->autopilot_target;
    dst->autopilot_station_target =
        src->autopilot_station_target;
    dst->autopilot_cargo = src->autopilot_cargo;
    dst->autopilot_state = src->autopilot_state;
    dst->autopilot_timer = src->autopilot_timer;
    dst->autopilot_last_pos = src->autopilot_last_pos;
    dst->autopilot_stuck_timer = src->autopilot_stuck_timer;
    dst->autopilot_teacher_valid = src->autopilot_teacher_valid;
    dst->autopilot_teacher_forward_blocked =
        src->autopilot_teacher_forward_blocked;
    dst->autopilot_teacher_allowed_mask =
        src->autopilot_teacher_allowed_mask;
    dst->autopilot_teacher_tick = src->autopilot_teacher_tick;
    dst->autopilot_teacher_action = src->autopilot_teacher_action;
    dst->autopilot_teacher_turn = src->autopilot_teacher_turn;
    dst->autopilot_teacher_thrust = src->autopilot_teacher_thrust;
    memcpy(dst->autopilot_teacher_features,
           src->autopilot_teacher_features,
           sizeof(dst->autopilot_teacher_features));
    dst->autopilot_decision_valid =
        src->autopilot_decision_valid;
    dst->autopilot_decision_action =
        src->autopilot_decision_action;
    dst->autopilot_decision_candidate_count =
        src->autopilot_decision_candidate_count;
    dst->autopilot_decision_reserved =
        src->autopilot_decision_reserved;
    dst->autopilot_decision_flags =
        src->autopilot_decision_flags;
    dst->autopilot_decision_score =
        src->autopilot_decision_score;
    dst->autopilot_decision_neural_score =
        src->autopilot_decision_neural_score;
    dst->autopilot_decision_route_risk =
        src->autopilot_decision_route_risk;
    dst->autopilot_decision_signal_quality =
        src->autopilot_decision_signal_quality;
    dst->hail_decision_valid = src->hail_decision_valid;
    dst->hail_decision_station = src->hail_decision_station;
    dst->hail_decision_candidate_count =
        src->hail_decision_candidate_count;
    dst->hail_decision_reserved = src->hail_decision_reserved;
    dst->hail_decision_flags = src->hail_decision_flags;
    dst->hail_decision_score = src->hail_decision_score;
    dst->hail_decision_signal_quality =
        src->hail_decision_signal_quality;
    dst->hail_decision_source_id = src->hail_decision_source_id;
    dst->server_brain_mode = src->server_brain_mode;
    memcpy(dst->last_damage_killer_token,
           src->last_damage_killer_token,
           sizeof(dst->last_damage_killer_token));
    dst->last_damage_cause = src->last_damage_cause;
    if (src->last_signed_nonce > dst->last_signed_nonce)
        dst->last_signed_nonce = src->last_signed_nonce;
    dst->legacy_recovery_save_pending =
        src->legacy_recovery_save_pending;
    server_player_clear_transient_input(dst);
    if (dst->docked)
        anchor_ship_in_station(dst, w);

    asset->operator_slot = (int16_t)dst_slot;
    asset->live_ship_ref = dst->ship_ref;
    asset->ship = dst->ship;
    (void)world_ship_asset_sync_from_player(w, dst);

    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        tow_link_t *link = &w->tow_links[i];
        if (link->active && entity_ref_equal(link->source, src_ship_ref)) {
            link->source = dst_ship_ref;
            link->revision = world_tow_next_revision(w);
        }
    }

    (void)world_rebind_player_slot_refs(w, dst_slot, src_slot);
    world_character_unbind_player(w, src_slot);
    src->ship_asset_id = SHIP_ASSET_ID_NONE;
    ship_cleanup(src->ship);
    memset(src->ship, 0, sizeof(*src->ship));
    (void)ship_manifest_bootstrap(src->ship);
    world_tow_rebuild_projections(w);
    world_refresh_station_hull_inventories(w);
    return true;
}

bool world_ship_asset_sync_from_player(world_t *w, server_player_t *sp) {
    if (!w || !sp || sp->ship_asset_id == SHIP_ASSET_ID_NONE) return false;
    int player_slot = player_slot_for_ptr(w, sp);
    if (player_slot < 0 || player_slot >= MAX_PLAYERS) return false;
    ship_asset_t *asset = world_ship_asset_by_id(w, sp->ship_asset_id);
    if (!asset || asset->destroyed ||
        asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
        asset->operator_kind != SHIP_ASSET_OPERATOR_PLAYER) {
        return false;
    }
    if (asset->operator_slot >= 0 &&
        asset->operator_slot < MAX_PLAYERS &&
        asset->operator_slot != player_slot &&
        w->players[asset->operator_slot].ship_asset_id == asset->asset_id) {
        return false;
    }
    if (!sp->ship ||
        (!entity_ref_is_none(asset->live_ship_ref) &&
         !world_ship_resolve(w, asset->live_ship_ref))) return false;
    asset->hull_class = sp->ship->hull_class;
    asset->operator_slot = (int16_t)player_slot;
    asset->live_ship_ref = sp->ship_ref;
    asset->ship = sp->ship;
    if (sp->docked && sp->current_station >= 0 && sp->current_station < MAX_STATIONS)
        asset->custody_station = (int16_t)sp->current_station;
    return true;
}

bool world_ship_asset_sync_from_npc(world_t *w, int npc_slot) {
    if (!w || npc_slot < 0 || npc_slot >= MAX_NPC_SHIPS) return false;
    npc_ship_t *npc = &w->npc_ships[npc_slot];
    if (!npc->active || npc->ship_asset_id == SHIP_ASSET_ID_NONE) return false;
    ship_asset_t *asset = world_ship_asset_by_id(w, npc->ship_asset_id);
    if (!asset || asset->destroyed ||
        asset->status != SHIP_ASSET_STATUS_ASSIGNED ||
        asset->operator_kind != SHIP_ASSET_OPERATOR_NPC) {
        return false;
    }
    const ship_t *src = world_npc_ship_for(w, npc_slot);
    if (!src) return false;
    asset->hull_class = src->hull_class;
    asset->operator_slot = (int16_t)npc_slot;
    asset->live_ship_ref = npc->ship_ref;
    asset->ship = npc->ship;
    if (npc->state == NPC_STATE_DOCKED &&
        npc->home_station >= 0 && npc->home_station < MAX_STATIONS) {
        asset->custody_station = (int16_t)npc->home_station;
    }
    return true;
}

static bool ship_asset_player_matches_owner(
    const world_t *w,
    const ship_asset_t *asset,
    const server_player_t *sp) {
    if (!w || !asset || !sp) return false;
    int player_slot = player_slot_for_ptr(w, sp);
    actor_principal_t player = actor_principal_none();
    if (player_slot < 0 ||
        !actor_principal_from_verified_player(sp, &player) ||
        !actor_principal_equal(&asset->owner_principal, &player)) {
        return false;
    }
    actor_resolution_result_t resolved =
        world_resolve_player_principal(w, &player);
    return (resolved.state == ACTOR_RESOLUTION_ONLINE ||
            resolved.state == ACTOR_RESOLUTION_GRACE) &&
           resolved.slot == player_slot;
}

static bool ship_asset_player_can_reclaim_bound(const world_t *w,
                                                const ship_asset_t *asset,
                                                const server_player_t *sp,
                                                int player_slot) {
    if (!asset || !sp || asset->destroyed ||
        asset->status == SHIP_ASSET_STATUS_DESTROYED) {
        return false;
    }
    if (ship_asset_player_matches_owner(w, asset, sp)) return true;
    actor_principal_t player = actor_principal_none();
    if (asset->loaner && actor_principal_from_verified_player(sp, &player) &&
        actor_principal_equal(&asset->borrower_principal, &player)) return true;
    return asset->owner_principal.kind == ACTOR_PRINCIPAL_STATION &&
           asset->borrower_principal.kind == ACTOR_PRINCIPAL_NONE &&
           asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
           asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
           asset->operator_slot == player_slot;
}

static bool ship_asset_assign_to_player(world_t *w, int player_slot,
                                        ship_asset_t *asset, int station_idx) {
    if (!w || !asset || asset->provenance == SHIP_ASSET_PROVENANCE_FLY_PURCHASE ||
        player_slot < 0 || player_slot >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_slot];
    if (asset->destroyed || asset->status == SHIP_ASSET_STATUS_DESTROYED)
        return false;
    if (asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
        !(asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
          asset->operator_slot == player_slot)) {
        return false;
    }
    if (!world_player_ship_slot_activate(w, player_slot)) return false;
    player_detach_all_tow_targets(w, sp);
    if (sp->ship_asset_id != SHIP_ASSET_ID_NONE &&
        sp->ship_asset_id != asset->asset_id) {
        ship_asset_t *old_asset = world_ship_asset_by_id(w, sp->ship_asset_id);
        if (old_asset && !old_asset->destroyed &&
            old_asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
            old_asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
            old_asset->operator_slot == player_slot) {
            if (!ship_asset_copy_ship(&old_asset->stored_ship, sp->ship))
                return false;
            old_asset->status = SHIP_ASSET_STATUS_STORED;
            old_asset->live_ship_ref = entity_ref_none();
            old_asset->ship = &old_asset->stored_ship;
            old_asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
            old_asset->operator_slot = -1;
            old_asset->borrower_principal = actor_principal_none();
            if (sp->current_station >= 0 && sp->current_station < MAX_STATIONS)
                old_asset->custody_station = (int16_t)sp->current_station;
        }
    }
    bool already_live =
        asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
        asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
        asset->operator_slot == player_slot &&
        world_ship_resolve(w, asset->live_ship_ref) == sp->ship;
    if (!already_live &&
        !ship_asset_copy_ship(sp->ship, &asset->stored_ship)) return false;
    sp->ship_asset_id = asset->asset_id;
    if (sp->ship->hull_class < 0 || sp->ship->hull_class >= HULL_CLASS_COUNT)
        sp->ship->hull_class = asset->hull_class;
    if (!(sp->ship->hull > 0.0f))
        sp->ship->hull = ship_max_hull(sp->ship);
    if (sp->ship->comm_range <= 0.0f)
        sp->ship->comm_range = 1500.0f;
    memset(sp->ship->towed_fragments, -1, sizeof(sp->ship->towed_fragments));
    memset(sp->ship->towed_pods, -1, sizeof(sp->ship->towed_pods));
    sp->ship->towed_count = 0;
    sp->ship->towed_pod_count = 0;
    sp->ship->towed_scaffold = -1;
    sp->ship->tractor_active = false;
    sp->current_station = (station_idx >= 0 && station_idx < MAX_STATIONS)
        ? station_idx
        : asset->custody_station;
    if (sp->current_station < 0 || sp->current_station >= MAX_STATIONS ||
        !station_exists(&w->stations[sp->current_station])) {
        sp->current_station = 0;
    }
    sp->nearby_station = sp->current_station;
    sp->docked = true;
    sp->in_dock_range = true;
    sp->docking_approach = false;
    sp->dock_berth = -1;
    anchor_ship_in_station(sp, w);
    asset->hull_class = sp->ship->hull_class;
    asset->status = SHIP_ASSET_STATUS_ASSIGNED;
    asset->operator_kind = SHIP_ASSET_OPERATOR_PLAYER;
    asset->operator_slot = (int16_t)player_slot;
    asset->live_ship_ref = sp->ship_ref;
    asset->ship = sp->ship;
    asset->custody_station = (int16_t)sp->current_station;
    if (asset->loaner && asset->owner_principal.kind == ACTOR_PRINCIPAL_STATION) {
        actor_principal_t borrower = actor_principal_none();
        if (actor_principal_from_verified_player(sp, &borrower))
            asset->borrower_principal = borrower;
    }
    if (!already_live) {
        ship_cleanup(&asset->stored_ship);
        memset(&asset->stored_ship, 0, sizeof(asset->stored_ship));
    }
    (void)world_ship_asset_sync_from_player(w, sp);
    gossip_dock_handshake(w, sp->current_station,
                          &sp->ship->knowledge);
    world_refresh_station_hull_inventories(w);
    return true;
}

static ship_asset_t *ship_asset_find_for_player(world_t *w, int player_slot,
                                               int station_idx,
                                               uint32_t excluded_asset_id) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return NULL;
    server_player_t *sp = &w->players[player_slot];
    if (station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx])) {
        station_idx = 0;
    }

    ship_asset_t *bound = world_ship_asset_by_id(w, sp->ship_asset_id);
    if (bound && bound->asset_id != excluded_asset_id &&
        ship_asset_player_can_reclaim_bound(w, bound, sp, player_slot) &&
        (bound->status == SHIP_ASSET_STATUS_STORED ||
         (bound->status == SHIP_ASSET_STATUS_ASSIGNED &&
          bound->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
          bound->operator_slot == player_slot))) {
        return bound;
    }

    for (int pass = 0; pass < 4; pass++) {
        for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
            ship_asset_t *asset = &w->ship_assets[i];
            if (!asset->active || asset->destroyed ||
                asset->asset_id == excluded_asset_id) continue;
            if (asset->status != SHIP_ASSET_STATUS_STORED &&
                !(asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
                  asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
                  asset->operator_slot == player_slot)) {
                continue;
            }
            actor_principal_t player = actor_principal_none();
            bool borrowed = asset->loaner &&
                actor_principal_from_verified_player(sp, &player) &&
                actor_principal_equal(&asset->borrower_principal, &player);
            if (pass < 2 ? !ship_asset_player_matches_owner(w, asset, sp) : !borrowed) continue;
            if ((pass % 2) == 0 && asset->custody_station != station_idx) continue;
            return asset;
        }
    }

    /* Recover at the closest station with a free loaner. */
    ship_asset_t *nearest = NULL;
    float nearest_distance = 1e18f;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (!asset->active || asset->destroyed ||
            asset->asset_id == excluded_asset_id) continue;
        if (asset->status != SHIP_ASSET_STATUS_STORED) continue;
        if (asset->provenance == SHIP_ASSET_PROVENANCE_FLY_PURCHASE) continue;
        int custody = asset->custody_station;
        if (custody < 0 || custody >= MAX_STATIONS ||
            (custody != station_idx &&
             !station_exists(&w->stations[custody]))) continue;
        actor_principal_t station_owner = actor_principal_none();
        if (!actor_principal_from_station(w, custody, &station_owner) ||
            !actor_principal_equal(
                &asset->owner_principal, &station_owner)) {
            continue;
        }
        if (!asset->loaner) continue;
        if (asset->borrower_principal.kind != ACTOR_PRINCIPAL_NONE) continue;
        /* Preserve local claims during saved-world restoration. */
        if (custody == station_idx) return asset;
        float distance = v2_dist_sq(w->stations[station_idx].pos,
                                    w->stations[custody].pos);
        if (distance < nearest_distance) {
            nearest = asset;
            nearest_distance = distance;
        }
    }
    return nearest;
}

bool player_issue_triangle(world_t *w, server_player_t *sp) {
    if (!w || !sp || !sp->ship || !sp->docked) return false;
    int slot = player_slot_for_ptr(w, sp);
    int station = sp->current_station;
    actor_principal_t owner = actor_principal_none();
    if (slot < 0 || station < 0 || station >= MAX_STATIONS ||
        !station_exists(&w->stations[station]) ||
        !actor_principal_from_verified_player(sp, &owner)) return false;

    ship_asset_t *prior = world_ship_asset_by_id(w, sp->ship_asset_id);
    if (prior && !prior->destroyed && !prior->loaner && sp->ship->hull > 0.0f)
        return prior->hull_class == HULL_CLASS_TRIANGLE;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *stored = &w->ship_assets[i];
        if (!stored->active || stored->destroyed ||
            stored->hull_class != HULL_CLASS_TRIANGLE ||
            !actor_principal_equal(&stored->owner_principal, &owner)) continue;
        return ship_asset_assign_to_player(w, slot, stored, station);
    }
    ship_asset_t *pilot = world_ship_asset_mint(
        w, HULL_CLASS_TRIANGLE, &owner, station,
        SHIP_ASSET_PROVENANCE_GENESIS, false, station);
    if (!pilot) return false;
    if (ship_asset_assign_to_player(w, slot, pilot, station)) return true;
    ship_cleanup(&pilot->stored_ship);
    memset(pilot, 0, sizeof(*pilot));
    world_refresh_station_hull_inventories(w);
    return false;
}

bool ship_asset_claim_for_player(world_t *w, int player_slot, int station_idx) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return false;
    if (station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx])) station_idx = 0;
    ship_asset_t *asset = ship_asset_find_for_player(
        w, player_slot, station_idx, SHIP_ASSET_ID_NONE);
    if (asset)
        return ship_asset_assign_to_player(w, player_slot, asset,
                                           asset->custody_station);

    server_player_t *sp = &w->players[player_slot];
    sp->ship_asset_id = SHIP_ASSET_ID_NONE;
    if (player_issue_triangle(w, sp)) return true;
    (void)shipyard_queue_station_hull_request(w, station_idx, HULL_CLASS_MINER);
    return false;
}

static bool player_has_assigned_ship_asset(const world_t *w,
                                           const server_player_t *sp) {
    int player_slot = player_slot_for_ptr(w, sp);
    if (player_slot < 0 || !sp) return false;
    const ship_asset_t *asset =
        world_ship_asset_by_id_const(w, sp->ship_asset_id);
    return asset && !asset->destroyed &&
           asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
           asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
           asset->operator_slot == player_slot;
}

static bool player_claim_waiting_ship_asset(world_t *w, server_player_t *sp) {
    if (player_has_assigned_ship_asset(w, sp)) return true;
    int player_slot = player_slot_for_ptr(w, sp);
    if (!w || !sp || player_slot < 0 || !sp->docked) return false;
    int station_idx = sp->current_station;
    if (station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx])) {
        station_idx = sp->nearby_station;
    }
    if (station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx])) {
        station_idx = 0;
    }
    return ship_asset_claim_for_player(w, player_slot, station_idx);
}

static void ship_asset_retire_player_asset(world_t *w, server_player_t *sp) {
    if (!w || !sp || sp->ship_asset_id == SHIP_ASSET_ID_NONE) return;
    ship_asset_t *asset = world_ship_asset_by_id(w, sp->ship_asset_id);
    if (!asset) return;
    if (sp->ship)
        (void)ship_asset_copy_ship(&asset->stored_ship, sp->ship);
    asset->destroyed = true;
    asset->status = SHIP_ASSET_STATUS_DESTROYED;
    asset->live_ship_ref = entity_ref_none();
    asset->ship = &asset->stored_ship;
    asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
    asset->operator_slot = -1;
    sp->ship_asset_id = SHIP_ASSET_ID_NONE;
    world_refresh_station_hull_inventories(w);
}

bool world_ship_assets_ensure_legacy_bindings(world_t *w) {
    if (!w) return false;
    bool ok = true;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (!asset->active) continue;
        if (asset->destroyed ||
            asset->status == SHIP_ASSET_STATUS_DESTROYED) {
            asset->destroyed = true;
            asset->status = SHIP_ASSET_STATUS_DESTROYED;
            asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
            asset->operator_slot = -1;
            asset->live_ship_ref = entity_ref_none();
            asset->ship = &asset->stored_ship;
            continue;
        }
        if (asset->status != SHIP_ASSET_STATUS_ASSIGNED) continue;

        bool valid_operator = false;
        int slot = asset->operator_slot;
        if (asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER) {
            valid_operator =
                slot >= 0 && slot < MAX_PLAYERS &&
                w->players[slot].connected &&
                w->players[slot].ship_asset_id == asset->asset_id;
        } else if (asset->operator_kind == SHIP_ASSET_OPERATOR_NPC) {
            valid_operator =
                slot >= 0 && slot < MAX_NPC_SHIPS &&
                w->npc_ships[slot].active &&
                w->npc_ships[slot].ship_asset_id == asset->asset_id;
        }
        if (valid_operator) {
            asset->live_ship_ref =
                asset->operator_kind == SHIP_ASSET_OPERATOR_PLAYER
                    ? w->players[slot].ship_ref
                    : w->npc_ships[slot].ship_ref;
            asset->ship = world_ship_resolve(w, asset->live_ship_ref);
            continue;
        }

        asset->status = SHIP_ASSET_STATUS_STORED;
        asset->operator_kind = SHIP_ASSET_OPERATOR_NONE;
        asset->operator_slot = -1;
        asset->live_ship_ref = entity_ref_none();
        asset->ship = &asset->stored_ship;
        if (asset->custody_station < 0 ||
            asset->custody_station >= MAX_STATIONS) {
            if (asset->build_station >= 0 &&
                asset->build_station < MAX_STATIONS) {
                asset->custody_station = asset->build_station;
            } else {
                asset->custody_station = 0;
            }
        }
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active || npc->ship_asset_id == SHIP_ASSET_ID_NONE) continue;
        ship_asset_t *asset = world_ship_asset_by_id(w, npc->ship_asset_id);
        if (asset && !asset->destroyed &&
            asset->status == SHIP_ASSET_STATUS_ASSIGNED &&
            asset->operator_kind == SHIP_ASSET_OPERATOR_NPC &&
            asset->operator_slot == n) {
            continue;
        }
        if (asset && !asset->destroyed &&
            asset->status == SHIP_ASSET_STATUS_STORED &&
            asset->owner_principal.kind == ACTOR_PRINCIPAL_STATION &&
            !asset->loaner) {
            actor_principal_t station_owner = actor_principal_none();
            if (!actor_principal_from_station(
                    w, npc->home_station, &station_owner) ||
                !actor_principal_equal(
                    &asset->owner_principal, &station_owner)) {
                npc->ship_asset_id = SHIP_ASSET_ID_NONE;
                continue;
            }
            const ship_t *src = world_npc_ship_for(w, n);
            if (!src) { ok = false; continue; }
            asset->hull_class = src->hull_class;
            asset->status = SHIP_ASSET_STATUS_ASSIGNED;
            asset->operator_kind = SHIP_ASSET_OPERATOR_NPC;
            asset->operator_slot = (int16_t)n;
            asset->live_ship_ref = npc->ship_ref;
            asset->ship = npc->ship;
            if (npc->home_station >= 0 && npc->home_station < MAX_STATIONS)
                asset->custody_station = (int16_t)npc->home_station;
            continue;
        }
        npc->ship_asset_id = SHIP_ASSET_ID_NONE;
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active || npc->ship_asset_id != SHIP_ASSET_ID_NONE) continue;
        actor_principal_t station_owner = actor_principal_none();
        if (!actor_principal_from_station(
                w, npc->home_station, &station_owner)) {
            ok = false;
            continue;
        }
        ship_asset_t *asset = world_ship_asset_mint(
            w, npc->ship->hull_class, &station_owner,
            npc->home_station,
            SHIP_ASSET_PROVENANCE_LEGACY, false, -1);
        if (!asset) { ok = false; continue; }
        const ship_t *src = world_npc_ship_for(w, n);
        if (!src) { ok = false; continue; }
        if (!ship_asset_copy_ship(&asset->stored_ship, src)) {
            ok = false;
            continue;
        }
        asset->status = SHIP_ASSET_STATUS_ASSIGNED;
        asset->operator_kind = SHIP_ASSET_OPERATOR_NPC;
        asset->operator_slot = (int16_t)n;
        asset->live_ship_ref = npc->ship_ref;
        asset->ship = npc->ship;
        ship_cleanup(&asset->stored_ship);
        memset(&asset->stored_ship, 0, sizeof(asset->stored_ship));
        npc->ship_asset_id = asset->asset_id;
    }
    world_refresh_station_hull_inventories(w);
    return ok;
}

static bool is_finished_good(commodity_t c);
static void sync_station_finished_inventory(station_t *st, commodity_t c);

static vec2 actor_stack_normal(int a, int b) {
    uint32_t h = (uint32_t)(a + 1) * 1103515245u ^
                 (uint32_t)(b + 1) * 2654435761u ^
                 0x9E3779B9u;
    float angle = ((float)(h & 0xFFFFu) / 65536.0f) * TWO_PI_F;
    return v2_from_angle(angle);
}

static bool launch_candidate_clear(const world_t *w, int player_slot,
                                   vec2 pos, float radius) {
    if (!w) return true;
    for (int p = 0; p < MAX_PLAYERS; p++) {
        if (p == player_slot) continue;
        const server_player_t *other = &w->players[p];
        if (!server_player_is_gameplay_ready(other) || other->docked) continue;
        const hull_def_t *hull = ship_hull_def(other->ship);
        float min_d = radius + hull->ship_radius + 32.0f;
        if (v2_dist_sq(pos, other->ship->pos) < min_d * min_d)
            return false;
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        const npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active || npc->state == NPC_STATE_DOCKED) continue;
        const hull_def_t *hull = npc_hull_def(npc);
        float min_d = radius + hull->ship_radius + 32.0f;
        if (v2_dist_sq(pos, npc->ship->pos) < min_d * min_d)
            return false;
    }
    return true;
}

vec2 player_launch_clear_position(const world_t *w, int player_slot,
                                  const station_t *st, const ship_t *ship,
                                  vec2 away) {
    const hull_def_t *hull = ship_hull_def(ship);
    float ship_r = hull ? hull->ship_radius : 18.0f;
    float len = v2_len(away);
    if (len <= 0.001f) away = v2(0.0f, -1.0f);
    else away = v2_scale(away, 1.0f / len);

    float launch_r = st->dock_radius + ship_r + STATION_DOCK_APPROACH_OFFSET + 90.0f;
    float min_r = st->radius + ship_r + 180.0f;
    if (launch_r < min_r) launch_r = min_r;
    vec2 base = v2_add(st->pos, v2_scale(away, launch_r));
    if (launch_candidate_clear(w, player_slot, base, ship_r)) return base;

    vec2 tangent = v2(-away.y, away.x);
    float step = ship_r * 2.0f + 44.0f;
    for (int i = 1; i <= 6; i++) {
        float side = (i & 1) ? 1.0f : -1.0f;
        float lane = (float)((i + 1) / 2);
        vec2 candidate = v2_add(base, v2_scale(tangent, side * lane * step));
        candidate = v2_add(candidate, v2_scale(away, lane * 18.0f));
        if (launch_candidate_clear(w, player_slot, candidate, ship_r))
            return candidate;
    }
    return base;
}

static vec2 player_launch_lane_for_berth(const station_t *st, int dock_berth,
                                  int player_slot, vec2 away) {
    float len = v2_len(away);
    if (len <= 1.0f) away = v2(0.0f, -1.0f);
    else away = v2_scale(away, 1.0f / len);

    int berth_count = st ? station_berth_count(st) : 0;
    if (berth_count <= 1) return away;

    int lane = dock_berth;
    if (lane < 0) lane = player_slot;
    if (lane < 0) lane = 0;
    lane %= berth_count;

    int berth_subslot = lane % 3; /* BERTHS_PER_DOCK */
    float offset = 0.0f;
    if (berth_subslot == 1) offset = -0.22f;
    else if (berth_subslot == 2) offset = 0.22f;
    if (lane >= 3) {
        int dock_lane = lane / 3;
        float dock_side = (dock_lane & 1) ? 1.0f : -1.0f;
        offset += dock_side * 0.08f * (float)((dock_lane + 1) / 2);
    }

    float angle = fixp_atan2f(away.y, away.x) + offset;
    return v2_from_angle(angle);
}

void player_apply_launch_impulse(server_player_t *sp, const station_t *st,
                                 int player_slot, bool infer_berth) {
    sp->boost_hold_timer = 0.0f;
    sp->ship->tractor_active = false;
    int berth = infer_berth ? find_best_berth(NULL, st, -1, sp->ship->pos)
                             : sp->dock_berth;
    vec2 away = v2_sub(sp->ship->pos, st->pos);
    away = player_launch_lane_for_berth(st, berth, player_slot, away);
    float len = v2_len(away);
    if (len <= 0.001f) {
        away = v2(0.0f, -1.0f);
        len = 1.0f;
    }
    sp->ship->angle = fixp_atan2f(away.y, away.x);
    sp->ship->vel = v2_scale(away, 95.0f / len);
}

static void launch_ship(world_t *w, server_player_t *sp) {
    if (!player_claim_waiting_ship_asset(w, sp)) {
        if (sp) {
            sp->docked = true;
            sp->in_dock_range = true;
            sp->docking_approach = false;
        }
        return;
    }
    if (sp->current_station < 0 || sp->current_station >= MAX_STATIONS ||
        !station_exists(&w->stations[sp->current_station])) {
        sp->current_station = (sp->nearby_station >= 0 &&
                               sp->nearby_station < MAX_STATIONS &&
                               station_exists(&w->stations[sp->nearby_station]))
            ? sp->nearby_station
            : 0;
    }
    sp->docked = false;
    sp->in_dock_range = false;
    sp->docking_approach = false;
    sp->nearby_station = -1;
    player_apply_launch_impulse(sp, &w->stations[sp->current_station],
                                player_slot_for_ptr(w, sp), false);
    SIM_LOG("[sim] player %d launched station=%d berth=%d pos=(%.1f,%.1f) vel=(%.1f,%.1f)\n",
            sp->id, sp->current_station, sp->dock_berth,
            sp->ship->pos.x, sp->ship->pos.y,
            sp->ship->vel.x, sp->ship->vel.y);
    emit_event(w, (sim_event_t){.type = SIM_EVENT_LAUNCH, .player_id = sp->id});
}

static int ship_towed_fragment_slot(world_t *w, entity_ref_t source,
                                    int asteroid_idx) {
    if (!w || entity_ref_is_none(source) || asteroid_idx < 0 ||
        asteroid_idx >= MAX_ASTEROIDS) return -1;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
    const tow_link_t *link = world_tow_link_for_target_const(w, target);
    return link && entity_ref_equal(link->source, source) &&
                   link->profile == TOW_PROFILE_SHIP_FRAGMENT
        ? (int)link->slot : -1;
}

/* The relationship pool owns live fragment custody. Target bindings and ship
 * arrays are compact projections for physics, saves, and wire compatibility. */
static bool player_attach_fragment(world_t *w, server_player_t *sp,
                                   int asteroid_idx) {
    int player_idx = player_slot_for_ptr(w, sp);
    if (!w || !sp || player_idx < 0 || asteroid_idx < 0 ||
        asteroid_idx >= MAX_ASTEROIDS || !w->asteroids[asteroid_idx].active) {
        return false;
    }
    asteroid_t *asteroid = &w->asteroids[asteroid_idx];
    int owner = asteroid_tractor_player(asteroid);
    if (asteroid_has_tractor(asteroid) && owner != player_idx) return false;

    int slot = ship_towed_fragment_slot(w, sp->ship_ref, asteroid_idx);
    if (slot < 0)
        slot = world_tow_link_count_for_source(
            w, sp->ship_ref, TOW_PROFILE_SHIP_FRAGMENT);
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
    return world_tow_link_set(
        w, sp->ship_ref, target, TOW_PROFILE_SHIP_FRAGMENT,
        slot, TOW_LINK_HELD);
}

static bool player_detach_fragment(world_t *w, server_player_t *sp,
                                   int asteroid_idx) {
    int player_idx = player_slot_for_ptr(w, sp);
    if (!w || !sp || player_idx < 0 || asteroid_idx < 0 ||
        asteroid_idx >= MAX_ASTEROIDS) {
        return false;
    }
    int slot = ship_towed_fragment_slot(w, sp->ship_ref, asteroid_idx);
    if (slot < 0) return false;
    asteroid_t *asteroid = &w->asteroids[asteroid_idx];
    if (asteroid_tractor_player(asteroid) == player_idx) {
        entity_ref_t target = world_entity_ref_for_slot(
            w, ENTITY_KIND_ASTEROID, asteroid_idx, -1);
        (void)world_tow_link_clear_target(w, target);
    }
    return true;
}

static int ship_towed_pod_slot(world_t *w, entity_ref_t source, int pod_idx) {
    if (!w || entity_ref_is_none(source) || pod_idx < 0 ||
        pod_idx >= MAX_CARGO_PODS) return -1;
    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    const tow_link_t *link = world_tow_link_for_target_const(w, target);
    return link && entity_ref_equal(link->source, source) &&
                   link->profile == TOW_PROFILE_SHIP_POD
        ? (int)link->slot : -1;
}

/* Mutate the player/pod relationship through the pool. Target bindings and
 * ship lists are rebuilt projections retained for physics, save, and wire
 * compatibility. */
static bool player_attach_cargo_pod(world_t *w, server_player_t *sp,
                                    int pod_idx) {
    int player_idx = player_slot_for_ptr(w, sp);
    if (!w || !sp || player_idx < 0 ||
        pod_idx < 0 || pod_idx >= MAX_CARGO_PODS ||
        !w->cargo_pods[pod_idx].active) {
        return false;
    }
    return world_cargo_pod_set_player_tractor(
        w, pod_idx, player_idx);
}

static bool player_detach_cargo_pod(world_t *w, server_player_t *sp,
                                    int pod_idx) {
    int player_idx = player_slot_for_ptr(w, sp);
    if (!w || !sp || player_idx < 0 ||
        pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) return false;
    int slot = ship_towed_pod_slot(w, sp->ship_ref, pod_idx);
    if (slot < 0) return false;
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (cargo_pod_player_tractor(pod) == player_idx) {
        world_cargo_pod_clear_tractor(w, pod_idx);
    }
    return true;
}

static void player_detach_all_tow_targets(world_t *w, server_player_t *sp) {
    if (!w || !sp) return;
    int16_t pods[10];
    int pod_count = sp->ship
        ? ship_towed_pod_count(sp->ship) : 0;
    if (pod_count > 0) {
        memcpy(pods, sp->ship->towed_pods,
               (size_t)pod_count * sizeof(pods[0]));
    }
    for (int i = 0; i < pod_count; i++) {
        if (pods[i] >= 0 && pods[i] < MAX_CARGO_PODS)
            world_cargo_pod_clear_tractor(w, pods[i]);
    }
    world_tow_links_clear_source(w, sp->ship_ref);
}

static tractor_binding_t *world_tow_target_binding(world_t *w,
                                                   entity_kind_t kind,
                                                   int index) {
    if (!w) return NULL;
    switch (kind) {
    case ENTITY_KIND_ASTEROID:
        return index >= 0 && index < MAX_ASTEROIDS
            ? &w->asteroids[index].tractor : NULL;
    case ENTITY_KIND_CARGO_POD:
        return index >= 0 && index < MAX_CARGO_PODS
            ? &w->cargo_pods[index].tractor : NULL;
    case ENTITY_KIND_SCAFFOLD:
        return index >= 0 && index < MAX_SCAFFOLDS
            ? &w->scaffolds[index].tractor : NULL;
    default:
        return NULL;
    }
}

static entity_ref_t world_tow_source_ref_from_binding(
    world_t *w, tractor_binding_t binding) {
    entity_ref_t source = entity_ref_none();
    switch (binding.kind) {
    case TRACTOR_SOURCE_PLAYER:
        if (binding.source_index >= 0 && binding.source_index < MAX_PLAYERS &&
            server_player_is_gameplay_ready(
                &w->players[binding.source_index])) {
            source = w->players[binding.source_index].ship_ref;
        }
        break;
    case TRACTOR_SOURCE_NPC:
        if (binding.source_index >= 0 &&
            binding.source_index < MAX_NPC_SHIPS &&
            w->npc_ships[binding.source_index].active) {
            source = w->npc_ships[binding.source_index].ship_ref;
        }
        break;
    case TRACTOR_SOURCE_STATION_MODULE:
        source = world_entity_ref_for_slot(
            w, ENTITY_KIND_STATION_MODULE, binding.source_index,
            binding.source_part);
        break;
    default:
        break;
    }
    if (!entity_ref_is_none(source) && binding.source_generation != 0 &&
        binding.source_generation != source.generation) {
        return entity_ref_none();
    }
    return source;
}

static bool world_tow_source_is_live(const world_t *w, entity_ref_t source) {
    if (!world_entity_ref_is_live(w, source)) return false;
    if (source.kind == ENTITY_KIND_SHIP) {
        if (source.index >= WORLD_PLAYER_SHIP_BASE &&
            source.index < WORLD_NPC_SHIP_BASE) {
            return server_player_is_gameplay_ready(
                &w->players[source.index - WORLD_PLAYER_SHIP_BASE]);
        }
        if (source.index >= WORLD_NPC_SHIP_BASE &&
            source.index < WORLD_SHIP_CAP) {
            return w->npc_ships[source.index - WORLD_NPC_SHIP_BASE].active;
        }
        return false;
    }
    return source.kind == ENTITY_KIND_STATION_MODULE;
}

static tow_profile_t world_tow_profile_for(entity_ref_t source,
                                           entity_ref_t target) {
    if (source.kind == ENTITY_KIND_STATION_MODULE &&
        target.kind == ENTITY_KIND_CARGO_POD)
        return TOW_PROFILE_MODULE_POD;
    if (source.kind != ENTITY_KIND_SHIP) return TOW_PROFILE_NONE;
    switch ((entity_kind_t)target.kind) {
    case ENTITY_KIND_ASTEROID: return TOW_PROFILE_SHIP_FRAGMENT;
    case ENTITY_KIND_CARGO_POD: return TOW_PROFILE_SHIP_POD;
    case ENTITY_KIND_SCAFFOLD: return TOW_PROFILE_SHIP_SCAFFOLD;
    default: return TOW_PROFILE_NONE;
    }
}

static int world_tow_projection_slot(const world_t *w, entity_ref_t source,
                                     entity_ref_t target) {
    if (!w || source.kind != ENTITY_KIND_SHIP) return 0;
    const ship_t *ship = world_ship_resolve_const(w, source);
    if (!ship) return 0;
    if (target.kind == ENTITY_KIND_ASTEROID) {
        for (int i = 0; i < ship_towed_fragment_count(ship); i++)
            if (ship->towed_fragments[i] == target.index) return i;
    } else if (target.kind == ENTITY_KIND_CARGO_POD) {
        int count = ship->towed_pod_count;
        int cap = (int)(sizeof(ship->towed_pods) / sizeof(ship->towed_pods[0]));
        if (count > cap) count = cap;
        for (int i = 0; i < count; i++)
            if (ship->towed_pods[i] == target.index) return i;
    }
    return 0;
}

static void world_tow_refresh_generation_liveness(world_t *w) {
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (!w->asteroids[i].active) w->asteroid_generation_live[i] = false;
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        if (!w->cargo_pods[i].active) w->cargo_pod_generation_live[i] = false;
    for (int i = 0; i < MAX_SCAFFOLDS; i++)
        if (!w->scaffolds[i].active) w->scaffold_generation_live[i] = false;
    for (int s = 0; s < MAX_STATIONS; s++) {
        for (int m = 0; m < MAX_MODULES_PER_STATION; m++) {
            if (!station_exists(&w->stations[s]) ||
                m >= w->stations[s].module_count) {
                w->station_module_generation_live[s][m] = false;
            }
        }
    }
}

static void world_tow_import_target_projection(world_t *w,
                                               entity_kind_t target_kind,
                                               int target_index) {
    entity_ref_t target = world_entity_ref_for_slot(
        w, target_kind, target_index, -1);
    if (entity_ref_is_none(target)) return;
    tractor_binding_t *binding = world_tow_target_binding(
        w, target_kind, target_index);
    if (!binding) return;
    tow_link_t *existing = world_tow_link_for_target(w, target);
    if (binding->kind == TRACTOR_SOURCE_NONE) {
        world_tow_link_retire(w, existing);
        return;
    }
    if (target_kind == ENTITY_KIND_CARGO_POD) {
        cargo_pod_t *pod = &w->cargo_pods[target_index];
        if (binding->kind == TRACTOR_SOURCE_PLAYER) {
            int player_idx = binding->source_index;
            actor_principal_t owner_before =
                pod->tow_owner_principal;
            bool owner_was_unattributed =
                owner_before.kind ==
                ACTOR_PRINCIPAL_UNATTRIBUTED;
            if (pod->tow_owner_quarantine_record_id == 0 &&
                pod->tow_owner_principal.kind ==
                    ACTOR_PRINCIPAL_NONE &&
                player_idx >= 0 &&
                player_idx < MAX_PLAYERS) {
                actor_principal_t player =
                    actor_principal_none();
                pod->tow_owner_principal =
                    actor_principal_from_verified_player(
                        &w->players[player_idx], &player)
                    ? player
                    : actor_principal_unattributed();
            }
            /*
             * UNATTRIBUTED custody is deliberately live-session-only. A raw
             * projection is allowed to preserve the already-linked holder,
             * but never to let a later numeric slot occupant claim a loaded
             * anonymous row.
             */
            if (owner_was_unattributed &&
                (!existing ||
                 player_idx < 0 ||
                 player_idx >= MAX_PLAYERS ||
                 !entity_ref_equal(
                     existing->source,
                     w->players[player_idx].ship_ref) ||
                 existing->profile !=
                     TOW_PROFILE_SHIP_POD)) {
                pod->tow_owner_principal = owner_before;
                world_tow_link_retire(w, existing);
                tractor_binding_clear(binding);
                return;
            }
            if (!cargo_pod_player_projection_authorized(
                    w, pod, player_idx)) {
                pod->tow_owner_principal = owner_before;
                world_tow_link_retire(w, existing);
                tractor_binding_clear(binding);
                return;
            }
        } else if (
            pod->tow_owner_quarantine_record_id != 0 ||
            pod->tow_owner_principal.kind !=
                ACTOR_PRINCIPAL_NONE) {
            world_tow_link_retire(w, existing);
            tractor_binding_clear(binding);
            return;
        }
    }
    entity_ref_t source = world_tow_source_ref_from_binding(w, *binding);
    tow_profile_t profile = world_tow_profile_for(source, target);
    if (entity_ref_is_none(source) || profile == TOW_PROFILE_NONE) {
        world_tow_link_retire(w, existing);
        tractor_binding_clear(binding);
        return;
    }
    if (existing && entity_ref_equal(existing->source, source) &&
        existing->profile == profile) return;
    int slot = world_tow_projection_slot(w, source, target);
    (void)world_tow_link_store(
        w, source, target, profile, slot, TOW_LINK_HELD);
}

static bool world_tow_project_link(world_t *w, tow_link_t *link) {
    if (!w || !link || !link->active ||
        !world_tow_source_is_live(w, link->source) ||
        !world_entity_ref_is_live(w, link->target) ||
        world_tow_profile_for(link->source, link->target) != link->profile) {
        return false;
    }
    tractor_binding_t binding = tractor_binding_for_source(link->source);
    ship_t *ship = link->source.kind == ENTITY_KIND_SHIP
        ? world_ship_resolve(w, link->source) : NULL;
    switch ((tow_profile_t)link->profile) {
    case TOW_PROFILE_SHIP_FRAGMENT:
        if (!ship) return false;
        if (link->source.index >= WORLD_NPC_SHIP_BASE) {
            if (ship->towed_count > 0) return false;
            world_tow_link_set_slot(w, link, 0);
        } else {
            int cap = (int)(sizeof(ship->towed_fragments) /
                            sizeof(ship->towed_fragments[0]));
            if (ship->towed_count >= cap || ship_tow_body_space(ship) <= 0)
                return false;
            world_tow_link_set_slot(w, link, ship->towed_count);
        }
        ship->towed_fragments[ship->towed_count++] = link->target.index;
        break;
    case TOW_PROFILE_SHIP_POD: {
        if (!ship || link->source.index >= WORLD_NPC_SHIP_BASE) return false;
        int player_idx =
            world_player_slot_from_ship_ref(link->source);
        if (link->target.index < 0 ||
            link->target.index >= MAX_CARGO_PODS ||
            !cargo_pod_player_projection_authorized(
                w, &w->cargo_pods[link->target.index],
                player_idx)) {
            return false;
        }
        int cap = (int)(sizeof(ship->towed_pods) /
                        sizeof(ship->towed_pods[0]));
        if (ship->towed_pod_count >= cap || ship_tow_body_space(ship) <= 0)
            return false;
        world_tow_link_set_slot(w, link, ship->towed_pod_count);
        ship->towed_pods[ship->towed_pod_count++] = link->target.index;
        break;
    }
    case TOW_PROFILE_SHIP_SCAFFOLD:
        if (!ship || ship->towed_scaffold >= 0) return false;
        world_tow_link_set_slot(w, link, 0);
        ship->towed_scaffold = link->target.index;
        break;
    case TOW_PROFILE_MODULE_POD:
        world_tow_link_set_slot(w, link, 0);
        break;
    default:
        return false;
    }
    world_tow_project_target_binding(w, link->target, binding);
    return true;
}

static void world_tow_rebuild_projections(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        tractor_binding_clear(&w->asteroids[i].tractor);
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        tractor_binding_clear(&w->cargo_pods[i].tractor);
    for (int i = 0; i < MAX_SCAFFOLDS; i++)
        tractor_binding_clear(&w->scaffolds[i].tractor);
    for (int i = 0; i < WORLD_SHIP_CAP; i++) {
        if (!w->ships[i].active) continue;
        ship_t *ship = &w->ships[i].component;
        ship->towed_count = 0;
        ship->towed_pod_count = 0;
        ship->towed_scaffold = -1;
        memset(ship->towed_fragments, -1, sizeof(ship->towed_fragments));
        memset(ship->towed_pods, -1, sizeof(ship->towed_pods));
    }
    /* Projection order is explicit and independent of relationship-pool slot
     * reuse. This keeps save/wire hold slots stable after a middle link is
     * released while leaving tow_links as the only relationship authority. */
    tow_link_t *ordered[MAX_TOW_LINKS];
    int count = 0;
    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        if (!w->tow_links[i].active) continue;
        tow_link_t *link = &w->tow_links[i];
        int j = count;
        while (j > 0 &&
               !world_tow_link_canonical_before(
                   ordered[j - 1], link)) {
            ordered[j] = ordered[j - 1];
            j--;
        }
        ordered[j] = link;
        count++;
    }
    for (int i = 0; i < count; i++) {
        tow_link_t *link = ordered[i];
        if (!world_tow_project_link(w, link))
            world_tow_link_retire(w, link);
    }
}

void world_cargo_pod_refresh_owner_projections(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        entity_ref_t target = world_entity_ref_for_slot(
            w, ENTITY_KIND_CARGO_POD, i, -1);
        if (entity_ref_is_none(target)) continue;
        tow_link_t *existing =
            world_tow_link_for_target(w, target);

        if (!actor_principal_is_canonical(
                &pod->tow_owner_principal) ||
            pod->tow_owner_quarantine_record_id != 0) {
            world_tow_link_retire(w, existing);
            tractor_binding_clear(&pod->tractor);
            continue;
        }
        if (pod->tow_owner_principal.kind ==
            ACTOR_PRINCIPAL_UNATTRIBUTED) {
            if (existing &&
                (existing->profile != TOW_PROFILE_SHIP_POD ||
                 world_player_slot_from_ship_ref(
                     existing->source) < 0)) {
                world_tow_link_retire(w, existing);
            }
            continue;
        }
        if (pod->tow_owner_principal.kind !=
            ACTOR_PRINCIPAL_PLAYER) {
            if (existing &&
                existing->profile == TOW_PROFILE_SHIP_POD) {
                world_tow_link_retire(w, existing);
            }
            continue;
        }

        actor_resolution_result_t resolved =
            world_resolve_player_principal(
                w, &pod->tow_owner_principal);
        bool live =
            (resolved.state == ACTOR_RESOLUTION_ONLINE ||
             resolved.state == ACTOR_RESOLUTION_GRACE) &&
            resolved.slot >= 0 &&
            resolved.slot < MAX_PLAYERS;
        entity_ref_t expected = live
            ? w->players[resolved.slot].ship_ref
            : entity_ref_none();
        if (existing &&
            (existing->profile != TOW_PROFILE_SHIP_POD ||
             !live ||
             !entity_ref_equal(existing->source, expected))) {
            world_tow_link_retire(w, existing);
            existing = NULL;
        }
        if (live && !existing) {
            (void)world_tow_link_store(
                w, expected, target,
                TOW_PROFILE_SHIP_POD, 0,
                TOW_LINK_HELD);
        }
    }
    world_tow_rebuild_projections(w);
}

void world_tow_links_refresh(world_t *w) {
    if (!w) return;
    world_tow_refresh_generation_liveness(w);

    for (int i = 0; i < MAX_TOW_LINKS; i++) {
        tow_link_t *link = &w->tow_links[i];
        if (!link->active) continue;
        if (!world_tow_source_is_live(w, link->source) ||
            !world_entity_ref_is_live(w, link->target)) {
            world_tow_link_retire(w, link);
        }
    }

    world_tow_rebuild_projections(w);
}

void world_tow_links_reconcile(world_t *w) {
    if (!w) return;
    world_tow_refresh_generation_liveness(w);

    /* Target-side fields are accepted only as compatibility commands from
     * save readers, tests, and older subsystem call sites. They are imported
     * once, then all live projections are cleared and rebuilt from links. */
    for (int i = 0; i < MAX_ASTEROIDS; i++)
        if (w->asteroids[i].active)
            world_tow_import_target_projection(w, ENTITY_KIND_ASTEROID, i);
    for (int i = 0; i < MAX_CARGO_PODS; i++)
        if (w->cargo_pods[i].active)
            world_tow_import_target_projection(w, ENTITY_KIND_CARGO_POD, i);
    for (int i = 0; i < MAX_SCAFFOLDS; i++)
        if (w->scaffolds[i].active)
            world_tow_import_target_projection(w, ENTITY_KIND_SCAFFOLD, i);

    world_cargo_pod_refresh_owner_projections(w);
    world_tow_links_refresh(w);
}

static void reconcile_tractor_relationships(world_t *w) {
    /* Runtime ticks validate the relation pool and rebuild read projections;
     * they never import target/ship mirrors back into authority. Legacy
     * imports happen only through the explicit world_tow_links_reconcile()
     * load/test boundary. */
    world_tow_links_refresh(w);
}

static void sync_docked_towed_pods(world_t *w, server_player_t *sp) {
    if (!w || !sp) return;
    vec2 pod_dir = v2_from_angle(sp->ship->angle + PI_F);
    float sync_range = fmaxf(180.0f, ship_tractor_range(sp->ship) * 1.5f);
    float sync_range_sq = sync_range * sync_range;
    for (int t = 0; t < sp->ship->towed_pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS || !w->cargo_pods[idx].active)
            continue;
        cargo_pod_t *pod = &w->cargo_pods[idx];
        if (cargo_pod_has_module_tractor(pod)) continue;
        int player_idx = player_slot_for_ptr(w, sp);
        if (cargo_pod_player_tractor(pod) != player_idx) continue;
        if (v2_dist_sq(pod->pos, sp->ship->pos) > sync_range_sq)
            continue;
        float spacing = 46.0f + 8.0f * (float)t;
        pod->pos = v2_add(sp->ship->pos, v2_scale(pod_dir, spacing));
        pod->vel = sp->ship->vel;
    }
}

static int station_first_dock_module(const station_t *st) {
    if (!st) return -1;
    for (int i = 0; i < st->module_count && i < MAX_MODULES_PER_STATION; i++) {
        const station_module_t *module = &st->modules[i];
        if (!module->scaffold && module->type == MODULE_DOCK)
            return i;
    }
    return -1;
}

static bool station_dock_can_tractor_trade_pod(const station_t *st,
                                               int module_idx,
                                               const cargo_pod_t *pod) {
    if (!st || !pod || !pod->active || pod->kind != CARGO_POD_CARGO ||
        cargo_pod_has_player_tractor(pod) || module_idx < 0 ||
        module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    const station_module_t *module = &st->modules[module_idx];
    return !module->scaffold && module->type == MODULE_DOCK;
}

static bool cargo_pod_is_station_market_pod(const world_t *w,
                                            const cargo_pod_t *pod,
                                            int station_idx) {
    int ps = -1, pm = -1;
    if (!w || !pod || station_idx < 0 || station_idx >= MAX_STATIONS)
        return false;
    if (!cargo_pod_module_tractor_indices(pod, &ps, &pm) ||
        ps != station_idx) {
        return false;
    }
    return station_dock_can_tractor_trade_pod(&w->stations[station_idx],
                                              pm, pod);
}

static int cargo_pod_station_trade_owner(const world_t *w,
                                         const cargo_pod_t *pod) {
    int custody = cargo_pod_custody_station(pod);
    if (custody >= 0) return custody;

    int ps = -1;
    int pm = -1;
    if (!w || !pod ||
        !cargo_pod_module_tractor_indices(pod, &ps, &pm) ||
        ps < 0 || ps >= MAX_STATIONS) {
        return -1;
    }
    return station_dock_can_tractor_trade_pod(&w->stations[ps], pm, pod)
        ? ps : -1;
}

static bool cargo_pod_set_station_dock_custody(world_t *w,
                                               int pod_idx,
                                               int station_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS ||
        station_idx < 0 || station_idx >= MAX_STATIONS) {
        return false;
    }
    station_t *st = &w->stations[station_idx];
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active || pod->kind != CARGO_POD_CARGO) return false;
    int dock_idx = station_first_dock_module(st);
    if (dock_idx < 0) return false;

    world_cargo_pod_clear_tractor(w, pod_idx);
    cargo_pod_set_station_custody(pod, station_idx);
    /* A perimeter intake keeps the pod visibly parked while the station
     * performs its provenance/trust check. Internal producer towing cannot
     * begin in the same tick as a player-to-station custody transfer. */
    pod->age = 0.0f;
    if (!world_cargo_pod_set_module_tractor(
            w, pod_idx, station_idx, dock_idx)) return false;

    st->modules[dock_idx].active_pulse = 1.0f;
    return true;
}

void cargo_pod_set_shell_frame(cargo_pod_t *pod, const cargo_unit_t *frame) {
    if (!pod || !frame || (commodity_t)frame->commodity != COMMODITY_FRAME)
        return;
    if (!cargo_pod_custody_charge_anchor_valid(pod) ||
        pod->custody_charge_total > 0) {
        return;
    }
    pod->shell_frame = *frame;
    pod->shell_frame.quantity = 1;
    pod->has_shell_frame = true;
}

bool cargo_pod_fold_shell_to_frame(cargo_pod_t *pod) {
    if (!pod || !pod->active || !pod->has_shell_frame ||
        (commodity_t)pod->shell_frame.commodity != COMMODITY_FRAME) {
        return false;
    }

    cargo_unit_t shell = pod->shell_frame;
    vec2 pos = pod->pos;
    vec2 vel = pod->vel;
    float radius = pod->radius;
    float rotation = pod->rotation;
    float spin = pod->spin;
    float age = pod->age;
    actor_principal_t tow_owner_principal =
        pod->tow_owner_principal;
    uint64_t tow_owner_quarantine_record_id =
        pod->tow_owner_quarantine_record_id;
    tractor_binding_t tractor = pod->tractor;
    uint8_t tow_hardpoint_tag =
        pod->tow_hardpoint_tag;
    int custody_station = cargo_pod_custody_station(pod);

    memset(pod, 0, sizeof(*pod));
    pod->active = true;
    pod->kind = CARGO_POD_CARGO;
    pod->commodity = COMMODITY_FRAME;
    pod->quantity = 1;
    pod->manifest_count = 1;
    pod->manifest_units[0] = shell;
    pod->pos = pos;
    pod->vel = vel;
    pod->radius = radius > 0.0f ? radius : 18.0f;
    pod->rotation = rotation;
    pod->spin = spin;
    pod->age = age;
    pod->tow_owner_principal =
        tow_owner_principal;
    pod->tow_owner_quarantine_record_id =
        tow_owner_quarantine_record_id;
    pod->tractor = tractor;
    pod->tow_hardpoint_tag =
        tow_hardpoint_tag;
    if (custody_station >= 0)
        cargo_pod_set_station_custody(pod, custody_station);
    return true;
}

int ship_towed_pods_manifest_count(const world_t *w, const ship_t *ship,
                                   commodity_t commodity) {
    if (!w || !ship || commodity >= COMMODITY_COUNT) return 0;
    int total = 0;
    for (int t = 0; t < ship->towed_pod_count && t < 10; t++) {
        int idx = ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        const cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!cargo_pod_has_exact_manifest(pod, commodity)) continue;
        total += (int)pod->manifest_count;
    }
    return total;
}

bool ship_towed_pods_take_manifest_unit(world_t *w, ship_t *ship,
                                        commodity_t commodity,
                                        cargo_unit_t *out_unit) {
    if (!w || !ship || !out_unit || commodity >= COMMODITY_COUNT)
        return false;
    for (int t = 0; t < ship->towed_pod_count && t < 10; t++) {
        int idx = ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!cargo_pod_has_exact_manifest(pod, commodity)) continue;
        if (!cargo_pod_custody_charge_anchor_valid(pod) ||
            pod->custody_charge_total > 0) {
            continue;
        }
        uint16_t unit_idx = (uint16_t)(pod->manifest_count - 1u);
        *out_unit = pod->manifest_units[unit_idx];
        memset(&pod->manifest_units[unit_idx], 0,
               sizeof(pod->manifest_units[unit_idx]));
        pod->manifest_count--;
        pod->quantity--;
        if (pod->manifest_count == 0) {
            if (!cargo_pod_fold_shell_to_frame(pod)) {
                world_cargo_pod_clear_tractor(w, idx);
                memset(pod, 0, sizeof(*pod));
            }
        }
        return true;
    }
    return false;
}

int spawn_cargo_pod(world_t *w, vec2 pos, vec2 vel, commodity_t commodity,
                    uint16_t quantity, cargo_pod_kind_t kind) {
    if (!w || commodity >= COMMODITY_COUNT || quantity == 0 ||
        kind == CARGO_POD_NONE) {
        return -1;
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (pod->active) continue;
        /* Retire the previous occupant before making this recyclable slot
         * active again. Otherwise an object removed and respawned in one
         * tick can inherit the prior generation and selection token. */
        world_cargo_pod_clear_tractor(w, i);
        memset(pod, 0, sizeof(*pod));
        pod->active = true;
        pod->kind = kind;
        pod->commodity = commodity;
        pod->quantity = quantity;
        pod->pos = pos;
        pod->vel = vel;
        pod->radius = (kind == CARGO_POD_GAS) ? 15.0f : 18.0f;
        pod->rotation = rand_range(&w->rng, 0.0f, TWO_PI_F);
        pod->spin = rand_range(&w->rng, -1.4f, 1.4f);
        pod->age = 0.0f;
        (void)world_entity_ref_for_slot(
            w, ENTITY_KIND_CARGO_POD, i, -1);
        return i;
    }
    return -1;
}

static bool cargo_pod_manifest_units_valid(commodity_t commodity,
                                           const cargo_unit_t *units,
                                           uint16_t unit_count) {
    if (commodity >= COMMODITY_COUNT || !units || unit_count == 0 ||
        unit_count > CARGO_POD_MANIFEST_CAP) {
        return false;
    }
    for (uint16_t i = 0; i < unit_count; i++) {
        if ((commodity_t)units[i].commodity != commodity)
            return false;
    }
    return true;
}

static int spawn_cargo_pod_with_manifest_internal(world_t *w, vec2 pos,
                                                  vec2 vel,
                                                  commodity_t commodity,
                                                  const cargo_unit_t *units,
                                                  uint16_t unit_count,
                                                  cargo_pod_kind_t kind,
                                                  float rotation,
                                                  float spin) {
    if (!w || kind == CARGO_POD_NONE ||
        !cargo_pod_manifest_units_valid(commodity, units, unit_count)) {
        return -1;
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (pod->active) continue;
        world_cargo_pod_clear_tractor(w, i);
        memset(pod, 0, sizeof(*pod));
        pod->active = true;
        pod->kind = kind;
        pod->commodity = commodity;
        pod->quantity = unit_count;
        pod->manifest_count = unit_count;
        memcpy(pod->manifest_units, units,
               (size_t)unit_count * sizeof(pod->manifest_units[0]));
        pod->pos = pos;
        pod->vel = vel;
        pod->radius = (kind == CARGO_POD_GAS) ? 15.0f : 18.0f;
        pod->rotation = rotation;
        pod->spin = spin;
        pod->age = 0.0f;
        (void)world_entity_ref_for_slot(
            w, ENTITY_KIND_CARGO_POD, i, -1);
        return i;
    }
    return -1;
}

int spawn_cargo_pod_with_manifest(world_t *w, vec2 pos, vec2 vel,
                                  commodity_t commodity,
                                  const cargo_unit_t *units,
                                  uint16_t unit_count,
                                  cargo_pod_kind_t kind) {
    if (!w || kind == CARGO_POD_NONE ||
        !cargo_pod_manifest_units_valid(commodity, units, unit_count)) {
        return -1;
    }
    return spawn_cargo_pod_with_manifest_internal(
        w, pos, vel, commodity, units, unit_count, kind,
        rand_range(&w->rng, 0.0f, TWO_PI_F),
        rand_range(&w->rng, -1.4f, 1.4f));
}

int spawn_cargo_pod_with_manifest_deterministic(world_t *w, vec2 pos,
                                                vec2 vel,
                                                commodity_t commodity,
                                                const cargo_unit_t *units,
                                                uint16_t unit_count,
                                                cargo_pod_kind_t kind,
                                                float rotation,
                                                float spin) {
    return spawn_cargo_pod_with_manifest_internal(
        w, pos, vel, commodity, units, unit_count, kind, rotation, spin);
}

static void drop_ship_cargo_pods(world_t *w, server_player_t *sp) {
    if (!w || !sp) return;
    /* Raw ore exists only in the explicit compatibility hopper. */
    for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++) {
        int units = (int)floorf(ship_cargo_amount(sp->ship,
                                                 (commodity_t)c) + 0.0001f);
        while (units > 0) {
            int q = units > CARGO_POD_UNIT_CAPACITY
                ? CARGO_POD_UNIT_CAPACITY : units;
            float angle = ((float)c * 1.618f) + (float)units * 0.37f;
            float dist = ship_hull_def(sp->ship)->ship_radius + 32.0f +
                         (float)(units % 5) * 7.0f;
            vec2 dir = v2_from_angle(angle);
            vec2 pos = v2_add(sp->ship->pos, v2_scale(dir, dist));
            vec2 vel = v2_add(sp->ship->vel, v2_scale(dir, 35.0f));
            (void)spawn_cargo_pod(w, pos, vel, (commodity_t)c, (uint16_t)q,
                                  CARGO_POD_CARGO);
            units -= q;
        }
    }
    /* Finished cargo keeps its exact unit identity in physical death-drop
     * pods; no synthetic quantity can replace manifest provenance. */
    for (int c = COMMODITY_RAW_ORE_COUNT; c < COMMODITY_COUNT; c++) {
        cargo_unit_t units[CARGO_POD_MANIFEST_CAP];
        uint16_t count = 0;
        for (uint16_t i = 0; i < sp->ship->manifest.count; i++) {
            const cargo_unit_t *unit = &sp->ship->manifest.units[i];
            if (unit->commodity != (uint8_t)c) continue;
            units[count++] = *unit;
            if (count < CARGO_POD_MANIFEST_CAP) continue;
            float angle = ((float)c * 1.618f) + (float)i * 0.37f;
            vec2 dir = v2_from_angle(angle);
            vec2 pos = v2_add(sp->ship->pos, v2_scale(dir,
                ship_hull_def(sp->ship)->ship_radius + 32.0f));
            vec2 vel = v2_add(sp->ship->vel, v2_scale(dir, 35.0f));
            (void)spawn_cargo_pod_with_manifest(
                w, pos, vel, (commodity_t)c, units, count,
                CARGO_POD_CARGO);
            count = 0;
        }
        if (count > 0) {
            float angle = ((float)c * 1.618f) + (float)count * 0.37f;
            vec2 dir = v2_from_angle(angle);
            vec2 pos = v2_add(sp->ship->pos, v2_scale(dir,
                ship_hull_def(sp->ship)->ship_radius + 32.0f));
            vec2 vel = v2_add(sp->ship->vel, v2_scale(dir, 35.0f));
            (void)spawn_cargo_pod_with_manifest(
                w, pos, vel, (commodity_t)c, units, count,
                CARGO_POD_CARGO);
        }
    }
}

static const uint8_t STARTER_KEPLER_FRAME_ORIGIN[8] =
    { 'K','E','P','L','E','R','v','1' };
static const uint8_t STARTER_PROSPECT_FRAME_ORIGIN[8] =
    { 'P','R','O','S','H','E','L','L' };
static const uint8_t STARTER_KEPLER_LASER_ORIGIN[8] =
    { 'K','E','P','L','A','S','R','1' };
enum { STARTER_FRAME_POD_UNITS = 16 };

static int starter_laser_module_reserve_units(void) {
    ship_t starter = {0};
    return (int)ceilf(upgrade_product_cost(&starter, SHIP_UPGRADE_MINING));
}

static int world_seed_frame_pod_near(world_t *w,
                                     int station_idx,
                                     vec2 pos,
                                     uint16_t count,
                                     const uint8_t origin[8],
                                     float rotation) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx]) ||
        !origin || count == 0 || count > CARGO_POD_MANIFEST_CAP) {
        return -1;
    }
    cargo_unit_t frames[16] = {{0}};
    for (uint16_t i = 0; i < count; i++) {
        if (!hash_legacy_migrate_unit(origin, COMMODITY_FRAME, i, &frames[i]))
            return -1;
        frames[i].origin_station = (uint8_t)station_idx;
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (pod->active) continue;
        memset(pod, 0, sizeof(*pod));
        pod->active = true;
        pod->kind = CARGO_POD_CARGO;
        pod->commodity = COMMODITY_FRAME;
        pod->quantity = count;
        pod->manifest_count = count;
        memcpy(pod->manifest_units, frames,
               (size_t)count * sizeof(frames[0]));
        pod->pos = pos;
        pod->vel = v2(0.0f, 0.0f);
        pod->radius = 18.0f;
        pod->rotation = rotation;
        pod->spin = 0.0f;
        world_cargo_pod_clear_tractor(w, i);
        return i;
    }
    return -1;
}

static int world_seed_kepler_frame_pod(world_t *w) {
    if (!w || !station_exists(&w->stations[1])) return -1;
    vec2 pos = v2_add(w->stations[1].pos, v2(320.0f, -80.0f));
    return world_seed_frame_pod_near(w, 1, pos, STARTER_FRAME_POD_UNITS,
                                     STARTER_KEPLER_FRAME_ORIGIN, 0.35f);
}

static int world_seed_prospect_frame_shell_pod(world_t *w) {
    if (!w || !station_exists(&w->stations[0])) return -1;
    const station_t *prospect = &w->stations[0];
    int furnace_idx = -1;
    for (int i = 0; i < prospect->module_count; i++) {
        if (prospect->modules[i].type == MODULE_FURNACE &&
            module_instance_input_ore(&prospect->modules[i]) ==
                COMMODITY_FERRITE_ORE) {
            furnace_idx = i;
            break;
        }
    }
    if (furnace_idx < 0) return -1;
    const station_module_t *furnace = &prospect->modules[furnace_idx];
    vec2 shell_pos = station_has_refinery_cluster(prospect)
        ? station_refinery_berth_position(prospect, REFINERY_FRAME_BERTH)
        : module_world_pos_ring(prospect, furnace->ring, furnace->slot);
    return world_seed_frame_pod_near(w, 0, shell_pos,
                                     STARTER_FRAME_POD_UNITS,
                                     STARTER_PROSPECT_FRAME_ORIGIN, 0.70f);
}

bool world_is_prospect_shell_reserve(const world_t *w, const cargo_pod_t *pod) {
    if (!w || !cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME) ||
        pod->manifest_count > STARTER_FRAME_POD_UNITS || pod->has_shell_frame ||
        pod->custody_station || !cargo_pod_custody_charge_anchor_valid(pod) ||
        pod->tow_owner_quarantine_record_id ||
        pod->tow_owner_principal.kind != ACTOR_PRINCIPAL_NONE ||
        !actor_principal_is_canonical(&pod->tow_owner_principal))
        return false;
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        cargo_unit_t expected;
        if (!hash_legacy_migrate_unit(STARTER_PROSPECT_FRAME_ORIGIN,
                                      COMMODITY_FRAME, i, &expected) ||
            memcmp(&expected, &pod->manifest_units[i], sizeof(expected)) != 0)
            return false;
    }

    const uint8_t *pub = pod->manifest_units[pod->manifest_count - 1].pub;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *other = &w->cargo_pods[i];
        if (other == pod || !other->active) continue;
        if (other->has_shell_frame && memcmp(other->shell_frame.pub, pub, 32) == 0)
            return false;
        if (other->manifest_count > CARGO_POD_MANIFEST_CAP) return false;
        for (uint16_t u = 0; u < other->manifest_count; u++)
            if (memcmp(other->manifest_units[u].pub, pub, 32) == 0) return false;
    }
    for (int i = 0; i < MAX_STATIONS; i++)
        if (manifest_find(&w->stations[i].manifest, pub) >= 0) return false;
    for (int i = 0; i < MAX_PLAYERS + MAX_NPC_SHIPS; i++)
        if (w->ships[i].active &&
            manifest_find(&w->ships[i].component.manifest, pub) >= 0) return false;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        if (!w->ship_assets[i].active) continue;
        const ship_t *ship = world_ship_asset_state_const(w, &w->ship_assets[i]);
        if (ship && manifest_find(&ship->manifest, pub) >= 0) return false;
    }
    return true;
}

static bool starter_frame_unit_matches(const cargo_unit_t *unit,
                                       const uint8_t origin[8]) {
    if (!unit || !origin ||
        (commodity_t)unit->commodity != COMMODITY_FRAME) {
        return false;
    }
    for (uint16_t i = 0; i < STARTER_FRAME_POD_UNITS; i++) {
        cargo_unit_t expected = {0};
        if (!hash_legacy_migrate_unit(origin, COMMODITY_FRAME, i,
                                      &expected)) {
            continue;
        }
        if (memcmp(unit->pub, expected.pub, sizeof(unit->pub)) == 0)
            return true;
    }
    return false;
}

static bool world_has_starter_frame_unit(const world_t *w,
                                         const uint8_t origin[8]) {
    if (!w || !origin) return false;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        if (pod->has_shell_frame &&
            starter_frame_unit_matches(&pod->shell_frame, origin)) {
            return true;
        }
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            if (starter_frame_unit_matches(&pod->manifest_units[u], origin))
                return true;
        }
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        for (uint16_t u = 0; u < st->manifest.count; u++) {
            if (starter_frame_unit_matches(&st->manifest.units[u], origin))
                return true;
        }
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        const ship_t *ship = w->npc_ships[n].ship;
        for (uint16_t u = 0; u < ship->manifest.count; u++) {
            if (starter_frame_unit_matches(&ship->manifest.units[u], origin))
                return true;
        }
    }
    for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
        if (!w->ship_assets[a].active) continue;
        const ship_t *ship =
            world_ship_asset_state_const(w, &w->ship_assets[a]);
        if (!ship) continue;
        for (uint16_t u = 0; u < ship->manifest.count; u++) {
            if (starter_frame_unit_matches(&ship->manifest.units[u], origin))
                return true;
        }
    }
    return false;
}

int world_ensure_starter_frame_pods(world_t *w) {
    if (!w) return 0;
    int seeded = 0;
    if (!world_has_starter_frame_unit(w, STARTER_KEPLER_FRAME_ORIGIN) &&
        world_seed_kepler_frame_pod(w) >= 0) {
        seeded++;
    }
    if (!world_has_starter_frame_unit(w, STARTER_PROSPECT_FRAME_ORIGIN) &&
        world_seed_prospect_frame_shell_pod(w) >= 0) {
        seeded++;
    }
    return seeded;
}

static bool starter_laser_module_unit_for_index(uint16_t index,
                                                cargo_unit_t *out) {
    int reserve_units = starter_laser_module_reserve_units();
    if (!out || index >= (uint16_t)reserve_units) return false;
    if (!hash_legacy_migrate_unit(STARTER_KEPLER_LASER_ORIGIN,
                                  COMMODITY_LASER_MODULE,
                                  index, out)) {
        return false;
    }
    out->origin_station = 1;
    return true;
}

static bool starter_laser_module_unit_matches(const cargo_unit_t *unit,
                                              uint16_t index) {
    if (!unit || (commodity_t)unit->commodity != COMMODITY_LASER_MODULE)
        return false;
    cargo_unit_t expected = {0};
    if (!starter_laser_module_unit_for_index(index, &expected)) return false;
    return memcmp(unit->pub, expected.pub, sizeof(unit->pub)) == 0;
}

static bool world_has_starter_laser_module_index(const world_t *w,
                                                 uint16_t index) {
    if (!w) return false;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            if (starter_laser_module_unit_matches(&pod->manifest_units[u],
                                                  index)) {
                return true;
            }
        }
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        for (uint16_t u = 0; u < st->manifest.count; u++) {
            if (starter_laser_module_unit_matches(&st->manifest.units[u],
                                                  index)) {
                return true;
            }
        }
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        if (!w->npc_ships[n].active) continue;
        const ship_t *ship = w->npc_ships[n].ship;
        for (uint16_t u = 0; u < ship->manifest.count; u++) {
            if (starter_laser_module_unit_matches(&ship->manifest.units[u],
                                                  index)) {
                return true;
            }
        }
    }
    for (int a = 0; a < MAX_SHIP_ASSETS; a++) {
        if (!w->ship_assets[a].active) continue;
        const ship_t *ship =
            world_ship_asset_state_const(w, &w->ship_assets[a]);
        if (!ship) continue;
        for (uint16_t u = 0; u < ship->manifest.count; u++) {
            if (starter_laser_module_unit_matches(&ship->manifest.units[u],
                                                  index)) {
                return true;
            }
        }
    }
    return false;
}

int world_ensure_starter_laser_module_reserve(world_t *w) {
    if (!w || !station_exists(&w->stations[1])) return 0;
    station_t *kepler = &w->stations[1];
    int reserve_units = starter_laser_module_reserve_units();
    int existing = station_finished_count(kepler, COMMODITY_LASER_MODULE);
    if (existing >= reserve_units) return 0;
    if (!station_manifest_bootstrap(kepler)) return 0;

    int seeded = 0;
    for (uint16_t i = 0;
         i < (uint16_t)reserve_units && existing + seeded < reserve_units;
         i++) {
        if (world_has_starter_laser_module_index(w, i)) continue;
        cargo_unit_t unit = {0};
        if (!starter_laser_module_unit_for_index(i, &unit)) continue;
        if (!station_manifest_push_with_chain(kepler, &unit, NULL)) break;
        seeded++;
    }
    if (seeded > 0)
        station_finished_sync(kepler, COMMODITY_LASER_MODULE);
    return seeded;
}

/*
 * The opening Laser Module reserve is real inventory, not a free refit.
 * Kepler pairs it with a finite, ordinary work order whose eight
 * recipe-provenanced Ferrite Ingots pay enough Kepler-local credit to buy
 * the live scarcity-priced reserve.  Players obtain those ingots through
 * Prospect's normal mine -> smelt -> physical cargo path.
 */
static bool kepler_has_complete_starter_laser_module_reserve(
    const world_t *w) {
    if (!w || !station_exists(&w->stations[1])) return false;
    const station_t *kepler = &w->stations[1];
    const ship_receipts_t *receipts =
        cargo_store_receipts_const(&kepler->cargo_store);
    if (!receipts ||
        receipts->count != kepler->manifest.count ||
        (receipts->count > 0 && !receipts->chains)) {
        return false;
    }
    int reserve_units = starter_laser_module_reserve_units();
    for (uint16_t index = 0; index < (uint16_t)reserve_units; index++) {
        bool found = false;
        cargo_unit_t expected = {0};
        if (!starter_laser_module_unit_for_index(index, &expected))
            return false;
        for (uint16_t unit = 0; unit < kepler->manifest.count; unit++) {
            if (memcmp(&kepler->manifest.units[unit], &expected,
                       sizeof(expected)) == 0 &&
                receipts->chains[unit].len == 0) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

int world_ensure_starter_mining_refit_work_order(world_t *w) {
    if (!w) return -1;
    /* The marker is the durable one-shot fact. Check it before inventory:
     * an inactive match means "consumed", even while the reserve is empty. */
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (starter_refit_work_order_matches(
                &w->contracts[i])) {
            return i;
        }
    }
    if (!kepler_has_complete_starter_laser_module_reserve(w)) return -1;

    int reserve_units = starter_laser_module_reserve_units();
    ship_t starter = {0};
    float refit_cost = upgrade_station_credit_cost(
        &w->stations[1], &starter, SHIP_UPGRADE_MINING, reserve_units);
    float unit_price = ceilf(refit_cost / (float)reserve_units);
    if (!isfinite(unit_price) || unit_price <= 0.0f) return -1;

    for (int i = MAX_CONTRACTS - 1; i >= 0; i--) {
        if (!contract_slot_available_for_post(&w->contracts[i]))
            continue;
        if (!starter_refit_work_order_init(
                &w->contracts[i], reserve_units,
                unit_price)) {
            return -1;
        }
        return i;
    }
    return -1;
}

static bool cargo_pod_fits_contract_exact(const cargo_pod_t *pod,
                                          const contract_t *ct);

static float black_market_pod_quote(const station_t *st,
                                    const cargo_pod_t *pod) {
    if (!st || !pod || !pod->active || pod->kind != CARGO_POD_CARGO ||
        pod->commodity >= COMMODITY_COUNT || pod->quantity == 0 ||
        !station_policy_accepts_contract_bound_cargo(st)) {
        return 0.0f;
    }

    commodity_t c = pod->commodity;
    float value = 0.0f;
    if (pod->manifest_count > 0) {
        if (pod->manifest_count != pod->quantity ||
            pod->manifest_count > CARGO_POD_MANIFEST_CAP) {
            return 0.0f;
        }
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            const cargo_unit_t *unit = &pod->manifest_units[u];
            if ((commodity_t)unit->commodity != c) return 0.0f;
            float unit_value = station_buy_price_unit(st, unit);
            if (unit_value <= FLOAT_EPSILON && st->base_price[c] > FLOAT_EPSILON) {
                unit_value = st->base_price[c] *
                    prefix_class_price_multiplier((int)unit->prefix_class);
            }
            unit_value *= mining_payout_multiplier((mining_grade_t)unit->grade);
            value += unit_value;
        }
    } else {
        float unit_value = station_buy_price(st, c);
        if (unit_value <= FLOAT_EPSILON && st->base_price[c] > FLOAT_EPSILON)
            unit_value = st->base_price[c];
        value = unit_value * (float)pod->quantity;
    }

    /* The carrier is itself one crafted frame.  Pricing only the payload
     * let buyers unfold and resell the shell as free material. */
    value += station_pod_shell_quote(st, pod, false);

    return value > FLOAT_EPSILON
        ? value * BLACK_MARKET_CARGO_MARKDOWN
        : 0.0f;
}

static float station_intake_pod_quote(world_t *w,
                                      server_player_t *sp,
                                      station_t *st,
                                      int station_idx,
                                      const cargo_pod_t *pod,
                                      bool *out_by_contract,
                                      int *out_contract_index,
                                      contract_t *out_staged_claim) {
    if (out_by_contract) *out_by_contract = false;
    if (out_contract_index) *out_contract_index = -1;
    if (out_staged_claim)
        memset(out_staged_claim, 0, sizeof(*out_staged_claim));
    if (!w || !sp || !st || !pod || !pod->active ||
        pod->shipment_id != 0 || pod->commodity >= COMMODITY_COUNT ||
        pod->quantity == 0) {
        return 0.0f;
    }
    commodity_t c = pod->commodity;
    int matched_contract = -1;
    for (int k = 0; k < MAX_CONTRACTS; k++) {
        contract_t *ct = &w->contracts[k];
        if (!ct->active || ct->station_index != station_idx) continue;
        if (!cargo_pod_fits_contract_exact(pod, ct)) continue;
        contract_t staged_claim = *ct;
        if (starter_refit_work_order_matches(ct)) {
            int needed = (int)ceilf(
                ct->quantity_needed - FLOAT_EPSILON);
            if (!contract_ownership_is_open(ct) ||
                needed <= 0 ||
                needed > CARGO_POD_MANIFEST_CAP ||
                pod->quantity != (uint16_t)needed) {
                continue;
            }
            bool trusted_batch = true;
            for (uint16_t unit = 0;
                 unit < pod->manifest_count; unit++) {
                cargo_receipt_station_evaluation_t evaluated =
                    cargo_receipt_evaluate_physical_origin_at_station(
                        w, station_idx,
                        &pod->manifest_units[unit]);
                if (!evaluated.accepted ||
                    evaluated.origin_station !=
                        (int)pod->manifest_units[unit].origin_station) {
                    trusted_batch = false;
                    break;
                }
            }
            if (!trusted_batch) continue;
        } else if (!contract_ownership_try_claim_player(
                       &staged_claim, w, sp->id)) {
            continue;
        }
        matched_contract = k;
        if (out_staged_claim)
            *out_staged_claim = staged_claim;
        break;
    }

    if (matched_contract < 0 &&
        station_policy_accepts_contract_bound_cargo(st)) {
        float value = black_market_pod_quote(st, pod);
        if (value > FLOAT_EPSILON) {
            if (out_by_contract) *out_by_contract = true;
            return value;
        }
    }

    float price = matched_contract >= 0
        ? contract_price(&w->contracts[matched_contract])
        : station_buy_price(st, c);
    if (price <= FLOAT_EPSILON && st->base_price[c] > FLOAT_EPSILON)
        price = st->base_price[c];
    if (price <= FLOAT_EPSILON) return 0.0f;

    float value = 0.0f;
    if (pod->manifest_count > 0) {
        if (pod->manifest_count != pod->quantity ||
            pod->manifest_count > CARGO_POD_MANIFEST_CAP) {
            return 0.0f;
        }
        for (uint16_t u = 0; u < pod->manifest_count; u++) {
            const cargo_unit_t *unit = &pod->manifest_units[u];
            if ((commodity_t)unit->commodity != c) return 0.0f;
            float unit_value = matched_contract >= 0
                ? price
                : station_buy_price_unit(st, unit);
            if (unit_value <= FLOAT_EPSILON && st->base_price[c] > FLOAT_EPSILON) {
                unit_value = st->base_price[c] *
                    prefix_class_price_multiplier((int)unit->prefix_class);
            }
            unit_value *= mining_payout_multiplier((mining_grade_t)unit->grade);
            value += unit_value;
        }
    } else {
        value = price * (float)pod->quantity;
    }
    /* Contract quantity remains payload-only, but ownership of the physical
     * frame shell transfers with the pod and must be paid for as inventory. */
    value += station_pod_shell_quote(st, pod, false);
    if (value <= FLOAT_EPSILON) return 0.0f;
    if (matched_contract >= 0) {
        if (out_by_contract) *out_by_contract = true;
        if (out_contract_index)
            *out_contract_index = matched_contract;
    }
    return value;
}

typedef struct {
    bool ready;
    bool by_contract;
    int contract_index;
    float value;
    uint16_t units;
    contract_t staged_claim;
    ledger_earn_stage_t ledger_stage;
    station_payout_stage_t payout_stage;
} station_intake_sale_t;

/*
 * Quote and validate one physical intake sale without mutating custody,
 * contracts, ledgers, or player statistics. The caller completes the tow-link
 * handoff first and then applies this bounded stage as one infallible commit.
 * This ordering is the at-most-once boundary: a failed detach/module transfer
 * can never leave a credit behind for a pod the player still controls.
 */
static bool station_intake_stage_pod_sale(
    world_t *w, server_player_t *sp, station_t *st,
    int station_idx, cargo_pod_t *pod,
    station_intake_sale_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!w || !sp || !st || !pod || !out) return false;

    bool by_contract = false;
    int contract_index = -1;
    contract_t staged_claim = {0};
    float value = station_intake_pod_quote(
        w, sp, st, station_idx, pod, &by_contract,
        &contract_index, &staged_claim);
    if (value <= FLOAT_EPSILON) return false;

    uint16_t units = pod->quantity;
    uint8_t ledger_identity[32];
    if (!server_player_copy_verified_pubkey(
            sp, ledger_identity)) {
        ledger_pubkey_from_token(
            sp->session_token, ledger_identity);
    }
    ledger_earn_stage_t ledger_stage = {0};
    if (!ledger_stage_pod_sale_by_pubkey(
            st, ledger_identity, value, units,
            (uint8_t)pod->commodity,
            &ledger_stage)) {
        return false;
    }
    uint8_t source_identity[32];
    cargo_pod_t identity_pod = *pod;
    if (identity_pod.manifest_count == 0 &&
        !identity_pod.has_shell_frame) {
        return false;
    }
    identity_pod.custody_station = 0;
    cargo_pod_clear_custody_charge_anchor(&identity_pod);
    if (!cargo_pod_selection_digest(&identity_pod, source_identity))
        return false;
    station_payout_stage_t payout_stage = {0};
    if (station_payout_prepare(
            w, station_idx, STATION_PAYOUT_POD_INTAKE,
            source_identity, ledger_identity, value,
            &payout_stage) != STATION_PAYOUT_PREPARE_READY) {
        return false;
    }

    *out = (station_intake_sale_t){
        .ready = true,
        .by_contract = by_contract,
        .contract_index = contract_index,
        .value = value,
        .units = units,
        .staged_claim = staged_claim,
        .ledger_stage = ledger_stage,
        .payout_stage = payout_stage,
    };
    return true;
}

static bool station_intake_commit_pod_sale(
    world_t *w, server_player_t *sp, station_t *st,
    int station_idx, int module_idx, cargo_pod_t *pod,
    const station_intake_sale_t *sale) {
    if (!w || !sp || !st || !pod || !sale || !sale->ready)
        return false;

    /*
     * The physical tow relation already belongs to the station module. Quote,
     * claimant, and the exact ledger row were staged before that handoff. The
     * bounded assignments below cannot fail, so custody and credit become
     * visible together and a retry observes station ownership before it can
     * ever reach another payout.
     */
    if (!station_payout_commit(w, &sale->payout_stage))
        return false;
    cargo_pod_set_station_custody(pod, station_idx);
    st->ledger[sale->ledger_stage.index] =
        sale->ledger_stage.row;
    st->ledger_count =
        sale->ledger_stage.ledger_count;
    sp->ship->stat_credits_earned += sale->value;

    if (sale->contract_index >= 0 &&
        sale->contract_index < MAX_CONTRACTS) {
        contract_t *ct = &w->contracts[sale->contract_index];
        contract_ownership_commit_staged_claim(
            ct, &sale->staged_claim);
        ct->quantity_needed -= (float)sale->units;
        if (ct->quantity_needed <= 0.01f) {
            ct->active = false;
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_CONTRACT_COMPLETE,
                .contract_complete.action = CONTRACT_TRACTOR});
        }
    }

    SIM_LOG("[intake] player %d sold %s crate (%u units) for %.0f cr at %s\n",
            sp->id, commodity_short_name(pod->commodity),
            (unsigned)sale->units, sale->value, st->name);
    uint8_t origin_station = UINT8_MAX;
    if (pod->manifest_count > 0) {
        origin_station = pod->manifest_units[0].origin_station;
        uint16_t count = pod->manifest_count;
        if (count > CARGO_POD_MANIFEST_CAP) count = CARGO_POD_MANIFEST_CAP;
        for (uint16_t i = 1; i < count; i++) {
            if (pod->manifest_units[i].origin_station != origin_station) {
                origin_station = UINT8_MAX;
                break;
            }
        }
    }
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_SELL, .player_id = sp->id,
        .sell = { .station = station_idx,
                  .grade = MINING_GRADE_COMMON,
                  .base_cr = (int)lroundf(sale->value),
                  .bonus_cr = 0,
                  .by_contract = sale->by_contract ? 1u : 0u,
                  .commodity = (uint8_t)pod->commodity,
                  .origin_station = origin_station,
                  .quantity = sale->units,
                  .module = (module_idx >= 0 &&
                             module_idx < MAX_MODULES_PER_STATION)
                      ? (uint8_t)module_idx : UINT8_MAX }});
    return true;
}

static bool cargo_pod_matches_buy_grade(const cargo_pod_t *pod,
                                        mining_grade_t grade) {
    if (!pod || grade >= MINING_GRADE_COUNT) return true;
    if (pod->manifest_count == 0)
        return grade == MINING_GRADE_COMMON;
    if (pod->manifest_count != pod->quantity) return false;
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        if ((mining_grade_t)pod->manifest_units[i].grade != grade)
            return false;
    }
    return true;
}

static bool cargo_pod_custody_charge_range(
    int64_t aggregate_total,
    uint16_t aggregate_units,
    uint16_t first_ordinal,
    uint16_t unit_count,
    int64_t *out_cost) {
    if (out_cost) *out_cost = 0;
    if (!out_cost || aggregate_total <= 0 ||
        aggregate_units == 0 ||
        first_ordinal > aggregate_units ||
        unit_count > aggregate_units - first_ordinal) {
        return false;
    }

    int64_t each = aggregate_total / (int64_t)aggregate_units;
    uint16_t remainder =
        (uint16_t)(aggregate_total % (int64_t)aggregate_units);
    uint32_t end =
        (uint32_t)first_ordinal + (uint32_t)unit_count;
    uint32_t bonus_begin =
        first_ordinal < remainder ? first_ordinal : remainder;
    uint32_t bonus_end = end < remainder ? end : remainder;
    *out_cost =
        each * (int64_t)unit_count +
        (int64_t)(bonus_end - bonus_begin);
    return true;
}

static int try_buy_station_market_pod(world_t *w,
                                      server_player_t *sp,
                                      station_t *st,
                                      int station_idx,
                                      commodity_t commodity,
                                      mining_grade_t grade,
                                      bool prefer_pod,
                                      uint16_t preferred_pod_idx) {
    if (!w || !sp || !st || station_idx < 0 ||
        station_idx >= MAX_STATIONS || commodity >= COMMODITY_COUNT) {
        return 0;
    }

    int best_idx = -1;
    float best_quote = 0.0f;
    int start = 0;
    int end = MAX_CARGO_PODS;
    if (prefer_pod) {
        if (preferred_pod_idx >= MAX_CARGO_PODS) return 0;
        start = (int)preferred_pod_idx;
        end = start + 1;
    }
    for (int i = start; i < end; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!cargo_pod_is_station_market_pod(w, pod, station_idx))
            continue;
        if (pod->commodity != commodity || pod->shipment_id != 0)
            continue;
        if (!cargo_pod_matches_buy_grade(pod, grade))
            continue;
        float quote = station_market_pod_sell_quote(st, pod);
        if (!isfinite(quote) || quote <= FLOAT_EPSILON ||
            quote > LEDGER_FLOAT_LIMIT) {
            continue;
        }
        best_idx = i;
        best_quote = quote;
        break;
    }
    if (best_idx < 0) return 0;

    int tow_space = ship_tow_body_space(sp->ship);
    if (tow_space <= 0) {
        SIM_LOG("[buy-pod] REJECT: tow slots full for c=%d\n", (int)commodity);
        return -1;
    }

    cargo_pod_t *pod = &w->cargo_pods[best_idx];
    cargo_pod_t staged_pod = *pod;
    cargo_pod_set_station_custody(&staged_pod, station_idx);
    staged_pod.custody_charge_total = (int64_t)llroundf(best_quote);
    staged_pod.custody_charge_unit_count = staged_pod.manifest_count;
    staged_pod.custody_charge_units_processed = 0;
    if (staged_pod.custody_charge_total <= 0 ||
        staged_pod.manifest_count == 0 ||
        !cargo_pod_ordered_manifest_digest(
            &staged_pod, staged_pod.custody_charge_manifest_digest) ||
        !cargo_pod_custody_charge_anchor_valid(&staged_pod)) {
        return -1;
    }
    if (!player_attach_cargo_pod(w, sp, best_idx)) return -1;
    cargo_pod_set_station_custody(pod, station_idx);
    pod->custody_charge_total = staged_pod.custody_charge_total;
    pod->custody_charge_unit_count =
        staged_pod.custody_charge_unit_count;
    pod->custody_charge_units_processed = 0;
    memcpy(pod->custody_charge_manifest_digest,
           staged_pod.custody_charge_manifest_digest,
           sizeof(pod->custody_charge_manifest_digest));
    vec2 pod_dir = v2_from_angle(sp->ship->angle + PI_F);
    float spacing = 46.0f + 8.0f * (float)sp->ship->towed_pod_count;
    pod->pos = v2_add(sp->ship->pos, v2_scale(pod_dir, spacing));
    pod->vel = sp->ship->vel;

    SIM_LOG("[buy-pod] OK player %d released station-held %s pod (%u units, charge on exit) at %s\n",
            sp->id, commodity_short_name(commodity),
            (unsigned)pod->quantity, st->name);
    return 1;
}

static bool station_owned_pod_inside_charge_boundary(const world_t *w,
                                                     int station_idx,
                                                     const cargo_pod_t *pod) {
    if (!w || !pod || station_idx < 0 || station_idx >= MAX_STATIONS)
        return false;
    const station_t *st = &w->stations[station_idx];
    if (!station_exists(st)) return false;

    const float range = CARGO_POD_DOCK_TRACTOR_RANGE;
    const float range_sq = range * range;
    bool saw_dock = false;
    for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
        const station_module_t *module = &st->modules[m];
        if (module->scaffold || module->type != MODULE_DOCK) continue;
        saw_dock = true;
        vec2 dock_pos = module_world_pos_ring(st, module->ring, module->slot);
        if (v2_dist_sq(pod->pos, dock_pos) <= range_sq)
            return true;
    }

    if (!saw_dock) {
        float center_range = fmaxf(range, st->dock_radius);
        if (v2_dist_sq(pod->pos, st->pos) <= center_range * center_range)
            return true;
    }
    return false;
}

static bool charge_station_owned_pod_if_due(world_t *w,
                                            int pod_idx,
                                            cargo_pod_t *pod) {
    (void)pod_idx;
    int station_idx = cargo_pod_custody_station(pod);
    int player_idx = cargo_pod_player_tractor(pod);
    if (!w || !pod || station_idx < 0 || player_idx < 0 ||
        player_idx >= MAX_PLAYERS) {
        return false;
    }
    if (station_owned_pod_inside_charge_boundary(w, station_idx, pod))
        return false;

    server_player_t *sp = &w->players[player_idx];
    if (!server_player_is_gameplay_ready(sp)) return false;
    station_t *st = &w->stations[station_idx];
    float cost = 0.0f;
    if (pod->custody_charge_total > 0) {
        int64_t remaining_cost = 0;
        if (!cargo_pod_custody_charge_anchor_valid(pod) ||
            pod->custody_charge_total >
                (int64_t)LEDGER_FLOAT_LIMIT ||
            !cargo_pod_custody_charge_range(
                pod->custody_charge_total,
                pod->custody_charge_unit_count,
                pod->custody_charge_units_processed,
                pod->manifest_count,
                &remaining_cost)) {
            return false;
        }
        cost = (float)remaining_cost;
    } else {
        if (!cargo_pod_custody_charge_anchor_valid(pod))
            return false;
        cost = station_market_pod_sell_quote(st, pod);
        if (cost <= FLOAT_EPSILON) return false;
    }

    if (server_player_can_use_pubkey_persistence(sp)) {
        ledger_force_debit_by_pubkey(st, sp->pubkey, cost, sp->ship);
    } else {
        ledger_force_debit(st, sp->session_token, cost, sp->ship);
    }
    cargo_pod_clear_station_custody(pod);

    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_BUY, .player_id = sp->id,
        .buy = { .station = station_idx,
                 .commodity = (uint8_t)pod->commodity,
                 .grade = (uint8_t)cargo_pod_manifest_best_grade(pod),
                 .cost = (int)lroundf(cost),
                 .quantity = pod->quantity }});
    SIM_LOG("[pod-charge] player %d cleared %s station boundary with pod %d: %.0f %s\n",
            sp->id, st->name, pod_idx, cost, st->currency_name);
    return true;
}

static bool cargo_pod_fits_contract_exact(const cargo_pod_t *pod,
                                          const contract_t *ct) {
    if (!pod || !ct || !ct->active) return false;
    if (ct->action != CONTRACT_TRACTOR) return false;
    if (ct->commodity < COMMODITY_RAW_ORE_COUNT) return false;
    if (pod->shipment_id != 0 || pod->commodity != ct->commodity) return false;
    if (pod->manifest_count == 0 || pod->manifest_count != pod->quantity)
        return false;
    if (pod->quantity <= 0) return false;
    int needed = (int)floorf(ct->quantity_needed + 0.0001f);
    if (needed < (int)pod->quantity) return false;
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        if (!contract_fit_is_ok(contract_fit_cargo_unit(
                ct, &pod->manifest_units[i]))) {
            return false;
        }
    }
    return true;
}

static void emergency_recover_ship(world_t *w, server_player_t *sp) {
    /* Pick respawn station first so the death event can name it for the
     * client overlay ("respawn -300 Helios credits"). */
    int best = 0;
    float best_d = 1e18f;
    for (int i = 0; i < MAX_STATIONS; i++) {
        if (!station_exists(&w->stations[i])) continue;
        float d = v2_dist_sq(sp->ship->pos, w->stations[i].pos);
        if (d < best_d) { best_d = d; best = i; }
    }
    ship_asset_t *replacement = ship_asset_find_for_player(
        w, sp->id, best, sp->ship_asset_id);
    if (replacement && replacement->custody_station >= 0 &&
        replacement->custody_station < MAX_STATIONS &&
        station_exists(&w->stations[replacement->custody_station])) {
        best = replacement->custody_station;
    }
    /* Charge the spawn fee against THAT station's ledger. Force-debit so
     * a bankrupt player still gets a ship — the negative balance becomes
     * the next-run mining target, which is the whole point of the debt
     * loop. Unlike player_seed_credits, this fires on EVERY respawn so
     * the cost of dying is visible and recurring. Identity-aware:
     * verified pubkey players debit their pubkey entry (the same one that
     * carries their earnings); legacy/pending players use session-token. */
    int fee = station_spawn_fee(&w->stations[best]);
    if (server_player_can_use_pubkey_persistence(sp)) {
        ledger_force_debit_by_pubkey(&w->stations[best], sp->pubkey,
                                     (float)fee, sp->ship);
    } else {
        ledger_force_debit(&w->stations[best], sp->session_token,
                           (float)fee, sp->ship);
    }

    sim_event_t death_ev = {
        .type = SIM_EVENT_DEATH, .player_id = sp->id,
        .subject_actor = {0},
        .source_actor = {0},
        .death = {
            .ore_mined = sp->ship->stat_ore_mined,
            .credits_earned = sp->ship->stat_credits_earned,
            .credits_spent = sp->ship->stat_credits_spent,
            .asteroids_fractured = sp->ship->stat_asteroids_fractured,
            .pos_x = sp->ship->pos.x,
            .pos_y = sp->ship->pos.y,
            .vel_x = sp->ship->vel.x,
            .vel_y = sp->ship->vel.y,
            .angle = sp->ship->angle,
            .cause = sp->last_damage_cause,
            .respawn_station = (uint8_t)best,
            .respawn_fee = (float)fee,
        }
    };
    death_ev.subject_actor = public_actor_id_unattributed();
    death_ev.source_actor = public_actor_id_unattributed();
    public_actor_id_t actor = public_actor_id_none();
    if (public_actor_id_from_verified_player(sp, &actor))
        death_ev.subject_actor = actor;
    if (public_actor_id_from_verified_player_token(
            w, sp->last_damage_killer_token, &actor, NULL)) {
        death_ev.source_actor = actor;
    }
    memcpy(death_ev.death.killer_token, sp->last_damage_killer_token, 8);
    emit_event(w, death_ev);
    bool pilot = sp->ship->hull_class == HULL_CLASS_TRIANGLE;
    ship_asset_retire_player_asset(w, sp);
    drop_ship_cargo_pods(w, sp);
    /* Reset attribution for next life. */
    memset(sp->last_damage_killer_token, 0, 8);
    sp->last_damage_cause = DEATH_CAUSE_UNKNOWN;
    clear_ship_cargo(sp->ship);
    player_detach_all_tow_targets(w, sp);
    sp->current_station = best;
    sp->nearby_station = best;
    sp->dock_berth = 0;
    sp->docked = true;
    sp->in_dock_range = true;
    sp->docking_approach = false;
    if (!(pilot && player_issue_triangle(w, sp)) &&
        !ship_asset_claim_for_player(w, sp->id, best)) {
        ship_cleanup(sp->ship);
        memset(sp->ship, 0, sizeof(*sp->ship));
        (void)ship_manifest_bootstrap(sp->ship);
        sp->ship->hull_class = HULL_CLASS_MINER;
        sp->ship->hull = 0.0f;
        sp->ship->angle = PI_F * 0.5f;
        sp->ship->comm_range = 1500.0f;
        memset(sp->ship->towed_fragments, -1, sizeof(sp->ship->towed_fragments));
        memset(sp->ship->towed_pods, -1, sizeof(sp->ship->towed_pods));
        sp->ship->towed_scaffold = -1;
        sp->ship->pos = dock_berth_pos(&w->stations[best], 0);
        sp->ship->vel = v2(0.0f, 0.0f);
    }
    SIM_LOG("[sim] player %d emergency recovered at station %d (fee %d, asset %u)\n",
            sp->id, best, fee, sp->ship_asset_id);
}

/* Apply hull damage with optional kill attribution. killer_token=NULL or
 * a zero-byte token means unattributed (environmental). cause is one of
 * death_cause_t — defaults to DEATH_CAUSE_UNKNOWN if zeroes. The
 * attribution is stored on the player so the eventual SIM_EVENT_DEATH
 * fires with the correct killer/cause even if the lethal blow lands
 * several ticks after the ramp-down begins. */
static void apply_ship_damage_attributed(world_t *w, server_player_t *sp, float damage,
                                          const uint8_t killer_token[8], uint8_t cause,
                                          vec2 source) {
    if (damage <= 0.0f) return;
    w->bumps[sp->id].speed = -1.0f;
    sp->ship->hull = fmaxf(0.0f, sp->ship->hull - damage);
    /* Record attribution if this hit is non-environmental, OR if no
     * prior attribution exists (so the FIRST cause sticks). Don't
     * overwrite an already-attributed killer. */
    bool has_attribution = (killer_token != NULL) &&
        (killer_token[0] | killer_token[1] | killer_token[2] | killer_token[3] |
         killer_token[4] | killer_token[5] | killer_token[6] | killer_token[7]) != 0;
    if (has_attribution) {
        memcpy(sp->last_damage_killer_token, killer_token, 8);
        sp->last_damage_cause = cause;
    } else if (sp->last_damage_cause == DEATH_CAUSE_UNKNOWN) {
        sp->last_damage_cause = cause;
    }
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_DAMAGE, .player_id = sp->id,
        .damage = {
            .amount = damage, .source_x = source.x, .source_y = source.y,
            .direction = v2_dist_sq(source, sp->ship->pos) > 0.0001f &&
                         (source.x != 0.0f || source.y != 0.0f)
                ? v2_norm(v2_sub(source, sp->ship->pos)) : v2(0, 0),
            .cause = cause, .fatal = sp->ship->hull <= 0.01f,
        },
    });
    if (sp->ship->hull <= 0.01f) emergency_recover_ship(w, sp);
}

static void apply_ship_damage(world_t *w, server_player_t *sp, float damage) {
    /* Environmental, unsourced — caller doesn't know where the hit
     * came from. Client treats source = (0,0) as "unknown" and skips
     * the directional indicator. */
    apply_ship_damage_attributed(w, sp, damage, NULL, DEATH_CAUSE_ASTEROID, v2(0.0f, 0.0f));
}

/* ================================================================== */
/* Ship collision                                                     */
/* ================================================================== */

/* The hull may already have separated when a frame is drawn. */
static void note_ship_bump(world_t *w, const server_player_t *sp, vec2 source,
                           float impact, uint8_t cause) {
    ship_bump_t *bump = &w->bumps[sp->id];
    if (sp->docked || impact < 12.0f || bump->speed < 0 || impact <= bump->speed) return;
    bump->direction = v2_norm(v2_sub(source, sp->ship->pos));
    bump->speed = impact;
    bump->cause = cause;
}

static void resolve_ship_circle(world_t *w, server_player_t *sp,
                                vec2 center, float radius,
                                int *collision_count) {
    float impact = resolve_ship_circle_pushback(sp->ship, center, radius);
    if (impact > 0.0f) {
        (*collision_count)++;
        note_ship_bump(w, sp, center, impact, DEATH_CAUSE_STATION);
    }
    if (impact <= 0.0f || sp->docked || w->player_only_mode) return;
    float dmg = collision_damage_for(impact, 1.0f);
    if (dmg > 0.0f) {
        /* Source = the offending station-module circle. Player's
         * directional indicator points at the wall they hit. */
        apply_ship_damage_attributed(w, sp, dmg, NULL, DEATH_CAUSE_STATION, center);
    }
}

/* Asteroid-vs-ship collision with relative velocity, kill attribution,
 * and size-scaled damage.
 *
 *   1. Damage uses |rel_vel . normal| (not just ship.vel) so a stationary
 *      ship hit by a fast rock takes the right impact.
 *   2. thrown_by_token attributes the kill during the ballistic window;
 *      self-damage is suppressed so your own thrown rocks don't kill you
 *      on the rebound.
 *   3. Damage scales with rock radius. An XL rock hits ~2.5× harder
 *      than an S-tier fragment. Free signal that bigger rocks matter. */
static void resolve_ship_asteroid_collision(world_t *w,
                                            server_player_t *sp,
                                            asteroid_t *a,
                                            int *collision_count) {
    /* Geometric push-out + mass-equal bounce live in sim_ship now;
     * player-only attribution / self-damage suppression sits on top. */
    vec2 asteroid_vel_before = a->vel;
    bool asteroid_dirty_before = a->net_dirty;
    float impact = resolve_ship_asteroid_pushback(sp->ship, a);
    if (w->player_only_mode) {
        a->vel = asteroid_vel_before;
        a->net_dirty = asteroid_dirty_before;
    }
    if (impact <= 0.0f) return;
    (*collision_count)++;
    note_ship_bump(w, sp, a->pos, impact, DEATH_CAUSE_ASTEROID);
    if (w->player_only_mode) return;

    /* Self-damage skip: your own ballistic rock can't hurt you. The
     * pushback already resolved geometrically; the first impact consumes
     * combat ownership whether it damages the target or not. */
    bool attributed = asteroid_is_ballistic(a);
    uint8_t thrown_token[8] = {0};
    if (attributed) {
        memcpy(thrown_token, a->thrown_by_token, sizeof(thrown_token));
        asteroid_clear_thrown(a);
    }
    bool self = attributed && memcmp(thrown_token, sp->session_token, 8) == 0;
    if (self) return;

    /* Size scaling: S-tier (~10) → 0.5×, M (~30) → 1.0×, XL (~60) →
     * ~2.0×, XXL (~80) → 2.5× cap. Free signal that bigger rocks
     * matter. */
    float size_mult = a->radius / 30.0f;
    if (size_mult < 0.5f) size_mult = 0.5f;
    if (size_mult > 2.5f) size_mult = 2.5f;
    float dmg = sp->docked ? 0.0f : collision_damage_for(impact, size_mult);
    if (dmg > 0.0f) {
        uint8_t cause = attributed ? DEATH_CAUSE_THROWN_ROCK : DEATH_CAUSE_ASTEROID;
        /* Source = rock position so the indicator points at the actual
         * incoming projectile, not the thrower. */
        apply_ship_damage_attributed(w, sp, dmg,
            attributed ? thrown_token : NULL, cause, a->pos);
    }
}

static void resolve_ship_corridor(world_t *w, server_player_t *sp,
                                  const geom_corridor_t *cor) {
    float impact = resolve_ship_corridor_pushback(sp->ship, cor);
    if (impact <= 0.0f || sp->docked) return;
    vec2 source = station_corridor_closest_point(cor, sp->ship->pos);
    note_ship_bump(w, sp, source, impact, DEATH_CAUSE_STATION);
    if (w->player_only_mode) return;
    float dmg = collision_damage_for(impact, 1.0f);
    if (dmg > 0.0f)
        apply_ship_damage_attributed(w, sp, dmg, NULL, DEATH_CAUSE_STATION, source);
}

/* ================================================================== */
/* Mining target                                                      */
/* ================================================================== */

/* Max asteroid tier mineable at each laser level. UI calls starter gear an
 * L1 laser; internally that is mining_level 0.
 *   L1/level 0: M
 *   L2/level 1: L
 *   L3/level 2: XL
 *   L4+/level 3: XXL */
asteroid_tier_t max_mineable_tier(int mining_level) {
    /* Tier enum is inverted: TIER_XXL=0 (toughest) -> TIER_S=4 (softest). */
    switch (mining_level) {
        case 0: return ASTEROID_TIER_M;
        case 1: return ASTEROID_TIER_L;
        case 2: return ASTEROID_TIER_XL;
        default: return ASTEROID_TIER_XXL;
    }
}

int mining_required_level_for_commodity(commodity_t commodity) {
    switch (commodity) {
    case COMMODITY_CUPRITE_ORE: return 1; /* L2 laser */
    case COMMODITY_CRYSTAL_ORE: return 2; /* L3 laser */
    default: return 0;
    }
}

bool mining_level_can_fracture_asteroid(int mining_level, const asteroid_t *a) {
    if (!a || !a->active || asteroid_is_collectible(a)) return false;
    if (mining_level < mining_required_level_for_commodity(a->commodity))
        return false;
    return (int)a->tier >= (int)max_mineable_tier(mining_level);
}

static bool hinted_target_in_mining_cone(vec2 muzzle, vec2 forward, const asteroid_t *a) {
    /* Multiplayer clients render asteroid positions slightly behind the
     * authoritative server. Give explicit target hints a small amount of
     * aim slack so fast-moving fracture shards still mine when the intent is
     * clear, without relaxing general fallback targeting. */
    const float aim_slack = 12.0f;
    vec2 to_a = v2_sub(a->pos, muzzle);
    float proj = v2_dot(to_a, forward);
    float perp = fabsf(v2_cross(to_a, forward));
    float effective_radius = a->radius + aim_slack;
    return perp <= effective_radius
        && proj >= -effective_radius
        && proj <= MINING_RANGE + effective_radius;
}

static int sim_find_mining_target(const world_t *w, vec2 origin, vec2 forward, int mining_level) {
    (void)mining_level; /* tier check moved to damage step */
    int best = -1;
    float best_dist = MINING_RANGE + 1.0f;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *a = &w->asteroids[i];
        if (!a->active || asteroid_is_collectible(a)) continue;
        vec2 to_a = v2_sub(a->pos, origin);
        float proj = v2_dot(to_a, forward);
        float perp = fabsf(v2_cross(to_a, forward));
        /* Ray-circle intersection: ray hits if perpendicular distance < radius */
        if (perp > a->radius) continue;
        /* Distance to surface along the ray (not center) */
        float surface_dist = proj - fixp_sqrtf(fmaxf(0.0f, a->radius * a->radius - perp * perp));
        if (surface_dist < -a->radius) continue; /* behind us */
        if (surface_dist > MINING_RANGE) continue; /* too far */
        /* Pick closest surface hit */
        float hit_dist = fmaxf(0.0f, surface_dist);
        if (hit_dist < best_dist) { best_dist = hit_dist; best = i; }
    }
    return best;
}

/* ================================================================== */
/* Station interactions                                               */
/* ================================================================== */

/* ledger_credit_supply declared in game_sim.h */

static bool manifest_unit_is_named_ingot(const cargo_unit_t *u) {
    return u && (cargo_kind_t)u->kind == CARGO_KIND_INGOT &&
           (ingot_prefix_t)u->prefix_class != INGOT_PREFIX_ANONYMOUS;
}

static bool manifest_unit_matches_market_buy(const cargo_unit_t *u,
                                             commodity_t commodity,
                                             mining_grade_t preferred_grade) {
    if (!u || u->commodity != (uint8_t)commodity) return false;
    if (preferred_grade < MINING_GRADE_COUNT &&
        u->grade != (uint8_t)preferred_grade) return false;
    return !manifest_unit_is_named_ingot(u);
}

static int SIGNAL_MAYBE_UNUSED
manifest_count_market_buy_units(const manifest_t *manifest,
                                commodity_t commodity,
                                mining_grade_t preferred_grade) {
    if (!manifest || !manifest->units) return 0;
    int n = 0;
    for (uint16_t i = 0; i < manifest->count; i++) {
        if (manifest_unit_matches_market_buy(&manifest->units[i],
                                             commodity, preferred_grade)) n++;
    }
    return n;
}

static int SIGNAL_MAYBE_UNUSED
manifest_find_market_buy_unit(const manifest_t *manifest,
                              commodity_t commodity,
                              mining_grade_t preferred_grade) {
    if (!manifest || !manifest->units) return -1;
    for (uint16_t i = 0; i < manifest->count; i++) {
        if (manifest_unit_matches_market_buy(&manifest->units[i],
                                             commodity, preferred_grade))
            return (int)i;
    }
    return -1;
}

static bool transfer_station_unit_to_ship(station_t *src, ship_t *dst, uint16_t idx) {
    cargo_unit_t unit = {0};
    cargo_receipt_chain_t chain = {0};

    if (!src || !dst) return false;
    if (!station_manifest_remove_with_chain(src, idx, &unit, &chain)) return false;
    if (!ship_manifest_push_with_chain(dst, &unit, &chain)) {
        (void)station_manifest_push_with_chain(src, &unit, &chain);
        return false;
    }
    return true;
}

static int SIGNAL_MAYBE_UNUSED
transfer_station_to_ship_by_commodity_ex(station_t *src, ship_t *dst,
                                         commodity_t commodity,
                                         mining_grade_t preferred_grade,
                                         int n) {
    if (!src || !dst || n <= 0) return 0;
    if (!station_manifest_bootstrap(src) || !ship_manifest_bootstrap(dst)) return 0;
    int moved = 0;
    bool allow_any_grade = (preferred_grade >= MINING_GRADE_COUNT);
    while (moved < n) {
        int idx = -1;
        if (!allow_any_grade)
            idx = manifest_find_first_cg(&src->manifest, commodity, preferred_grade);
        if (idx < 0) {
            for (uint16_t i = 0; i < src->manifest.count; i++) {
                if (src->manifest.units[i].commodity == (uint8_t)commodity) {
                    idx = (int)i;
                    break;
                }
            }
        }
        if (idx < 0) break;
        if (!transfer_station_unit_to_ship(src, dst, (uint16_t)idx)) break;
        moved++;
    }
    return moved;
}

static bool station_take_pod_shell_frame(station_t *st,
                                         cargo_unit_t *unit,
                                         cargo_receipt_chain_t *chain) {
    if (!st || !unit || !chain) return false;
    if (!station_manifest_bootstrap(st)) return false;
    for (uint16_t i = 0; i < st->manifest.count; i++) {
        if (st->manifest.units[i].commodity != (uint8_t)COMMODITY_FRAME)
            continue;
        if (!station_manifest_remove_with_chain(st, i, unit, chain))
            return false;
        sync_station_finished_inventory(st, COMMODITY_FRAME);
        return true;
    }
    return false;
}

static void station_restore_pod_shell_frame(station_t *st,
                                            const cargo_unit_t *unit,
                                            const cargo_receipt_chain_t *chain) {
    if (!st || !unit || !chain) return;
    if ((commodity_t)unit->commodity != COMMODITY_FRAME) return;
    (void)station_manifest_push_with_chain(st, unit, chain);
    sync_station_finished_inventory(st, COMMODITY_FRAME);
}

static const cargo_receipt_chain_t *ship_receipt_chain_at(
    const ship_t *ship, uint16_t index) {
    const ship_receipts_t *receipts = ship_get_receipts_const(ship);
    if (!receipts || !receipts->chains || index >= receipts->count)
        return NULL;
    return &receipts->chains[index];
}

static bool ship_manifest_unit_trusted_at_station(
    const world_t *w, const ship_t *ship, uint16_t index, int station_index) {
    if (!w || !ship || !ship->manifest.units ||
        index >= ship->manifest.count ||
        station_index < 0 || station_index >= MAX_STATIONS) {
        return false;
    }
    cargo_receipt_station_evaluation_t evaluated =
        cargo_receipt_evaluate_at_station(
            w, station_index, &ship->manifest.units[index],
            ship_receipt_chain_at(ship, index));
    return evaluated.accepted;
}

static bool is_finished_good(commodity_t c) {
    return c >= COMMODITY_RAW_ORE_COUNT && c < COMMODITY_COUNT;
}

static void sync_station_finished_inventory(station_t *st, commodity_t c) {
    station_finished_sync(st, c);
}

/* ================================================================== */
/* Delivery credit shipments                                          */
/* ================================================================== */

static const float DELIVERY_ORIGIN_CREDIT_RATE = 0.10f;
static const uint32_t DELIVERY_DUE_TICKS = 120u * 60u * 8u; /* 8 minutes */

static bool delivery_shipment_source_identity(
    const delivery_shipment_t *shipment, uint8_t out[32]) {
    static const uint8_t domain[] = "signal/delivery-shipment-source/v1";
    if (out) memset(out, 0, 32);
    if (!shipment || !out || !shipment->active ||
        shipment->shipment_id == 0 || shipment->quantity_bound == 0 ||
        shipment->quantity_bound > MAX_DELIVERY_BOUND_CARGO) {
        return false;
    }
    uint8_t header[8] = {0};
    wire_write_u16_le(header, shipment->shipment_id);
    header[2] = shipment->origin_station;
    header[3] = shipment->destination_station;
    header[4] = shipment->contract_index;
    header[5] = shipment->commodity;
    wire_write_u16_le(&header[6], shipment->quantity_bound);
    sha256_ctx_t hash;
    sha256_init(&hash);
    sha256_update(&hash, domain, sizeof(domain) - 1u);
    sha256_update(&hash, header, sizeof(header));
    for (uint16_t i = 0; i < shipment->quantity_bound; i++)
        sha256_update(&hash, shipment->cargo_pub[i], 32);
    sha256_final(&hash, out);
    return bytes_any(out, 32);
}

static bool fragment_payout_source_identity(asteroid_t *fragment,
                                            uint8_t out[32]) {
    uint8_t zero_player_pub[32] = {0};
    if (out) memset(out, 0, 32);
    if (!fragment || !out || !fragment->active ||
        !fragment->fracture_child) {
        return false;
    }
    if (!bytes_any(fragment->fragment_pub,
                   sizeof(fragment->fragment_pub))) {
        mining_fragment_pub_compute(
            fragment->fracture_seed, zero_player_pub, 0,
            fragment->fragment_pub);
    }
    if (!bytes_any(fragment->fragment_pub,
                   sizeof(fragment->fragment_pub))) {
        return false;
    }
    memcpy(out, fragment->fragment_pub, 32);
    return true;
}

static void player_ledger_force_debit_at(server_player_t *sp, station_t *st,
                                         float amount) {
    if (!sp || !st || amount <= 0.0f) return;
    if (server_player_can_use_pubkey_persistence(sp))
        ledger_force_debit_by_pubkey(st, sp->pubkey, amount, sp->ship);
    else
        ledger_force_debit(st, sp->session_token, amount, sp->ship);
}

static bool delivery_shipment_pod_active(const world_t *w,
                                         const delivery_shipment_t *shipment) {
    if (!w || !shipment || shipment->shipment_id == 0) return false;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active || pod->kind != CARGO_POD_CARGO) continue;
        if (pod->shipment_id == shipment->shipment_id) return true;
    }
    return false;
}

static int delivery_towed_pod_slot_for_shipment(const world_t *w,
                                                const server_player_t *sp,
                                                const delivery_shipment_t *shipment) {
    if (!w || !sp || !shipment || shipment->shipment_id == 0) return -1;
    for (int t = 0; t < sp->ship->towed_pod_count && t < 10; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        const cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!pod->active || pod->kind != CARGO_POD_CARGO) continue;
        if (pod->shipment_id != shipment->shipment_id) continue;
        if (pod->commodity != (commodity_t)shipment->commodity) continue;
        int player_idx = cargo_pod_player_tractor(pod);
        if (player_idx >= 0 && player_idx != sp->id) continue;
        return t;
    }
    return -1;
}

static bool delivery_materialize_pod_manifest(cargo_pod_t *pod,
                                              const delivery_shipment_t *shipment,
                                              uint16_t cargo_offset,
                                              uint16_t expected_quantity) {
    if (!pod || !shipment || expected_quantity == 0 ||
        expected_quantity > CARGO_POD_MANIFEST_CAP ||
        cargo_offset > shipment->quantity_bound ||
        cargo_offset + expected_quantity > shipment->quantity_bound ||
        cargo_offset + expected_quantity > MAX_DELIVERY_BOUND_CARGO) {
        return false;
    }
    if (!pod->active || pod->kind != CARGO_POD_CARGO ||
        pod->commodity != (commodity_t)shipment->commodity ||
        pod->quantity != expected_quantity ||
        pod->shipment_id != shipment->shipment_id) {
        return false;
    }
    if (pod->manifest_count > 0) {
        if (pod->manifest_count != expected_quantity) return false;
        for (uint16_t i = 0; i < expected_quantity; i++) {
            const cargo_unit_t *want =
                &shipment->cargo_units[cargo_offset + i];
            const cargo_unit_t *have = &pod->manifest_units[i];
            if ((commodity_t)have->commodity != (commodity_t)shipment->commodity ||
                memcmp(have->pub, want->pub, sizeof(have->pub)) != 0) {
                return false;
            }
        }
        return true;
    }

    if (!cargo_pod_custody_charge_anchor_valid(pod) ||
        pod->custody_charge_total > 0) {
        return false;
    }
    memset(pod->manifest_units, 0, sizeof(pod->manifest_units));
    for (uint16_t i = 0; i < expected_quantity; i++) {
        const cargo_unit_t *unit = &shipment->cargo_units[cargo_offset + i];
        if ((commodity_t)unit->commodity != (commodity_t)shipment->commodity)
            return false;
        pod->manifest_units[i] = *unit;
    }
    pod->manifest_count = expected_quantity;
    pod->quantity = expected_quantity;
    return true;
}

static bool delivery_transfer_towed_pod_to_station_custody(
                                       world_t *w,
                                       server_player_t *sp,
                                       delivery_shipment_t *shipment,
                                       uint16_t cargo_offset,
                                       uint16_t expected_quantity,
                                       int station_idx) {
    int tow_slot = delivery_towed_pod_slot_for_shipment(w, sp, shipment);
    if (!w || !sp || !shipment || tow_slot < 0 ||
        station_idx < 0 || station_idx >= MAX_STATIONS ||
        station_first_dock_module(&w->stations[station_idx]) < 0) {
        return false;
    }
    int pod_idx = sp->ship->towed_pods[tow_slot];
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!delivery_materialize_pod_manifest(pod, shipment, cargo_offset,
                                           expected_quantity)) {
        return false;
    }
    pod->shipment_id = 0;
    if (!player_detach_cargo_pod(w, sp, pod_idx)) return false;
    return cargo_pod_set_station_dock_custody(w, pod_idx, station_idx);
}

static uint64_t delivery_receipt_nonce(const delivery_shipment_t *shipment) {
    if (!shipment) return 0;
    return (uint64_t)shipment->shipment_id
         | ((uint64_t)shipment->origin_station << 16)
         | ((uint64_t)shipment->destination_station << 24)
         | ((uint64_t)shipment->commodity << 32);
}

static void delivery_receipt_anchor(const delivery_shipment_t *shipment,
                                    uint8_t out[32]) {
    if (!out) return;
    uint8_t buf[16 + MAX_DELIVERY_BOUND_CARGO * 32] = {0};
    if (!shipment) {
        sha256_bytes(buf, sizeof(buf), out);
        return;
    }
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
    sha256_bytes(buf, sizeof(buf), out);
}

static void delivery_emit_receipt_memory(world_t *w,
                                         server_player_t *sp,
                                         station_t *dest,
                                         const delivery_shipment_t *shipment,
                                         float payout) {
    if (!w || !sp || !dest || !shipment) return;
    if (shipment->quantity_delivered == 0) return;
    if (shipment->origin_station < MAX_STATIONS) {
        station_t *origin = &w->stations[shipment->origin_station];
        if (origin != dest && station_exists(origin)) {
            station_faction_adjust_relation_to(
                dest, origin->faction_id, 1);
            station_faction_adjust_relation_to(
                origin, dest->faction_id, 1);
        }
    }
    market_memory_t memory = {0};
    if (!market_memory_from_delivery_receipt(
            shipment->origin_station,
            shipment->destination_station,
            (commodity_t)shipment->commodity,
            shipment->quantity_delivered,
            payout,
            w->tick,
            delivery_receipt_nonce(shipment),
            &memory)) {
        return;
    }

    knowledge_item_t item;
    if (!knowledge_item_from_market_memory(&memory, &item)) return;
    delivery_receipt_anchor(shipment, item.chain_anchor);

    knowledge_view_configure(&dest->knowledge, STATION_KNOWN_ITEM_CAP);
    knowledge_view_insert(&dest->knowledge, &item);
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
        knowledge_view_reinforce_route_reputation(&dest->knowledge, &reputation);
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
        knowledge_view_reinforce_station_trust(&dest->knowledge, &trust);
    }
    knowledge_view_forget_contract(&dest->knowledge,
                                   (uint8_t)CONTRACT_DELIVERY,
                                   shipment->destination_station,
                                   (commodity_t)shipment->commodity);

    knowledge_view_configure(&sp->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
    knowledge_view_insert(&sp->ship->knowledge, &item);
    if (reputation.active)
        knowledge_view_reinforce_route_reputation(&sp->ship->knowledge, &reputation);
    if (trust.active)
        knowledge_view_reinforce_station_trust(&sp->ship->knowledge, &trust);
    knowledge_view_forget_contract(&sp->ship->knowledge,
                                   (uint8_t)CONTRACT_DELIVERY,
                                   shipment->destination_station,
                                   (commodity_t)shipment->commodity);
}

static void delivery_emit_default_memory(world_t *w,
                                         server_player_t *sp,
                                         station_t *observer,
                                         const delivery_shipment_t *shipment,
                                         float value_hint) {
    if (!w || !shipment) return;
    if (shipment->destination_station >= MAX_STATIONS) return;
    commodity_t commodity = (commodity_t)shipment->commodity;
    if (commodity >= COMMODITY_COUNT) return;

    market_memory_t risk = {0};
    if (!market_memory_from_station_risk(
            shipment->destination_station,
            (uint8_t)CONTRACT_DELIVERY,
            commodity,
            1,
            value_hint,
            w->tick,
            &risk)) {
        return;
    }

    station_t *dest = &w->stations[shipment->destination_station];
    if (station_exists(dest)) {
        knowledge_view_configure(&dest->knowledge, STATION_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_station_trust(&dest->knowledge, &risk);
        knowledge_view_forget_contract(&dest->knowledge,
                                       (uint8_t)CONTRACT_DELIVERY,
                                       shipment->destination_station,
                                       commodity);
    }
    if (observer && observer != dest && station_exists(observer) &&
        station_exists(dest)) {
        if (station_faction_is_pirate_economy(observer)) {
            station_faction_adjust_relation_to(
                dest, observer->faction_id, -5);
            station_faction_adjust_relation_to(
                observer, dest->faction_id, -2);
        }
        knowledge_view_configure(&observer->knowledge, STATION_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_station_trust(&observer->knowledge, &risk);
        knowledge_view_forget_contract(&observer->knowledge,
                                       (uint8_t)CONTRACT_DELIVERY,
                                       shipment->destination_station,
                                       commodity);
    }
    if (sp) {
        knowledge_view_configure(&sp->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        knowledge_view_reinforce_station_trust(&sp->ship->knowledge, &risk);
        knowledge_view_forget_contract(&sp->ship->knowledge,
                                       (uint8_t)CONTRACT_DELIVERY,
                                       shipment->destination_station,
                                       commodity);
    }
}

static delivery_shipment_t *delivery_active_for_contract(world_t *w,
                                                         const server_player_t *player,
                                                         int contract_index) {
    if (!w || !player || contract_index < 0) return NULL;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_player(
                shipment, w, player->id)) {
            continue;
        }
        if (shipment->contract_index != (uint8_t)contract_index) continue;
        if (shipment->status == DELIVERY_SHIPMENT_CLEARED ||
            shipment->status == DELIVERY_SHIPMENT_BLACK_MARKET_SOLD) {
            continue;
        }
        return shipment;
    }
    return NULL;
}

static delivery_shipment_t *delivery_alloc_shipment(world_t *w) {
    if (!w) return NULL;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (shipment->active &&
            shipment->status != DELIVERY_SHIPMENT_CLEARED &&
            shipment->status != DELIVERY_SHIPMENT_DEFAULTED &&
            shipment->status != DELIVERY_SHIPMENT_BLACK_MARKET_SOLD) {
            continue;
        }
        memset(shipment, 0, sizeof(*shipment));
        shipment->active = true;
        if (w->next_delivery_shipment_id == 0)
            w->next_delivery_shipment_id = 1;
        shipment->shipment_id = w->next_delivery_shipment_id++;
        if (w->next_delivery_shipment_id == 0)
            w->next_delivery_shipment_id = 1;
        return shipment;
    }
    return NULL;
}

static bool delivery_contract_has_source(const contract_t *ct) {
    return ct && ct->action == CONTRACT_DELIVERY &&
           ct->target_index >= 0 &&
           ct->target_index < MAX_STATIONS;
}

static int delivery_find_source_stock_unit(const station_t *origin,
                                           const contract_t *ct) {
    if (!origin || !ct || !origin->manifest.units) return -1;
    for (uint16_t i = 0; i < origin->manifest.count; i++) {
        const cargo_unit_t *unit = &origin->manifest.units[i];
        if (!contract_fit_is_ok(contract_fit_cargo_unit(ct, unit))) continue;
        if (ct->proof_flags == 0 &&
            (cargo_kind_t)unit->kind == CARGO_KIND_INGOT &&
            (ingot_prefix_t)unit->prefix_class != INGOT_PREFIX_ANONYMOUS) {
            continue;
        }
        return (int)i;
    }
    return -1;
}

static int delivery_source_stock_count(const station_t *origin,
                                       const contract_t *ct) {
    if (!origin || !ct || !origin->manifest.units) return 0;
    int count = 0;
    for (uint16_t i = 0; i < origin->manifest.count; i++) {
        const cargo_unit_t *unit = &origin->manifest.units[i];
        if (!contract_fit_is_ok(contract_fit_cargo_unit(ct, unit))) continue;
        if (ct->proof_flags == 0 &&
            (cargo_kind_t)unit->kind == CARGO_KIND_INGOT &&
            (ingot_prefix_t)unit->prefix_class != INGOT_PREFIX_ANONYMOUS) {
            continue;
        }
        count++;
    }
    return count;
}

static void delivery_restore_shipment_to_origin(station_t *origin,
                                                delivery_shipment_t *shipment,
                                                int count) {
    if (!origin || !shipment || count <= 0) return;
    if (count > MAX_DELIVERY_BOUND_CARGO) count = MAX_DELIVERY_BOUND_CARGO;
    for (int i = 0; i < count; i++) {
        if (shipment->cargo_units[i].commodity >= COMMODITY_COUNT) continue;
        (void)station_manifest_push_with_chain(origin,
                                               &shipment->cargo_units[i],
                                               &shipment->cargo_chains[i]);
    }
}

static int delivery_pickup_from_origin(world_t *w, server_player_t *sp,
                                       contract_t *ct,
                                       int contract_index) {
    if (!w || !sp || !ct || !delivery_contract_has_source(ct)) return 0;
    contract_t staged_contract = *ct;
    if (!contract_ownership_try_claim_player(
            &staged_contract, w, sp->id)) {
        return 0;
    }
    int origin_idx = ct->target_index;
    if (sp->current_station != origin_idx) return 0;
    if (delivery_active_for_contract(w, sp, contract_index)) return 0;
    station_t *origin = &w->stations[origin_idx];
    if (!station_exists(origin)) return 0;
    if (!station_manifest_bootstrap(origin)) {
        return 0;
    }
    if (ship_tow_body_space(sp->ship) <= 0) return 0;
    int stock = delivery_source_stock_count(origin, ct);
    if (stock <= 0) return 0;
    int needed = (int)ceilf(ct->quantity_needed);
    if (needed <= 0) needed = 1;
    int take = needed;
    if (take > stock) take = stock;
    if (take > MAX_DELIVERY_BOUND_CARGO) take = MAX_DELIVERY_BOUND_CARGO;
    if (take <= 0) return 0;
    delivery_shipment_t scratch = {0};
    scratch.active = true;
    scratch.origin_station = (uint8_t)origin_idx;
    scratch.destination_station = ct->station_index;
    scratch.contract_index = (uint8_t)contract_index;
    scratch.debtor_player = UINT8_MAX;
    if (!delivery_ownership_assign_player(
            &scratch, w, sp->id))
        return 0;
    scratch.commodity = (uint8_t)ct->commodity;
    scratch.status = DELIVERY_SHIPMENT_PICKED_UP;
    scratch.due_tick = w->tick + DELIVERY_DUE_TICKS;

    /*
     * Resolve both durable owners before consuming the physical pod shell.
     * A token-only/unverified actor must leave station inventory byte-inert.
     */
    cargo_unit_t shell_frame = {0};
    cargo_receipt_chain_t shell_chain = {0};
    if (!station_take_pod_shell_frame(
            origin, &shell_frame, &shell_chain)) {
        return 0;
    }

    int moved = 0;
    float debt = 0.0f;
    while (moved < take) {
        int idx = delivery_find_source_stock_unit(origin, ct);
        if (idx < 0) break;
        cargo_unit_t unit = {0};
        cargo_receipt_chain_t chain = {0};
        if (!station_manifest_remove_with_chain(origin, (uint16_t)idx,
                                                &unit, &chain)) {
            break;
        }
        memcpy(scratch.cargo_pub[moved], unit.pub, 32);
        scratch.cargo_units[moved] = unit;
        scratch.cargo_chains[moved] = chain;
        moved++;
        float unit_debt = station_sell_price(origin, ct->commodity);
        if (unit_debt <= 0.0f)
            unit_debt = station_buy_price(origin, ct->commodity);
        debt += unit_debt;
    }
    if (moved <= 0) {
        station_restore_pod_shell_frame(origin, &shell_frame, &shell_chain);
        return 0;
    }

    delivery_shipment_t *shipment = delivery_alloc_shipment(w);
    if (!shipment) {
        station_restore_pod_shell_frame(origin, &shell_frame, &shell_chain);
        delivery_restore_shipment_to_origin(origin, &scratch, moved);
        sync_station_finished_inventory(origin, ct->commodity);
        return 0;
    }
    uint16_t id = shipment->shipment_id;
    *shipment = scratch;
    shipment->active = true;
    shipment->shipment_id = id;
    shipment->quantity_total = (uint16_t)moved;
    shipment->quantity_bound = (uint16_t)moved;
    shipment->debt_principal = debt;
    shipment->destination_payout = contract_price(ct) * (float)moved;
    shipment->origin_completion_credit = debt * DELIVERY_ORIGIN_CREDIT_RATE;
    vec2 pod_dir = v2_from_angle(sp->ship->angle + PI_F);
    vec2 pod_pos = v2_add(sp->ship->pos, v2_scale(pod_dir, 46.0f));
    int pod_idx = spawn_cargo_pod_with_manifest(
        w, pod_pos, sp->ship->vel, ct->commodity,
        scratch.cargo_units, (uint16_t)moved, CARGO_POD_CARGO);
    if (pod_idx < 0 || ship_tow_body_space(sp->ship) <= 0) {
        station_restore_pod_shell_frame(origin, &shell_frame, &shell_chain);
        delivery_restore_shipment_to_origin(origin, shipment, moved);
        sync_station_finished_inventory(origin, ct->commodity);
        memset(shipment, 0, sizeof(*shipment));
        return 0;
    }
    w->cargo_pods[pod_idx].shipment_id = shipment->shipment_id;
    cargo_pod_set_shell_frame(&w->cargo_pods[pod_idx], &shell_frame);
    if (!player_attach_cargo_pod(w, sp, pod_idx)) {
        station_restore_pod_shell_frame(origin, &shell_frame, &shell_chain);
        delivery_restore_shipment_to_origin(origin, shipment, moved);
        sync_station_finished_inventory(origin, ct->commodity);
        world_cargo_pod_clear_tractor(w, pod_idx);
        memset(&w->cargo_pods[pod_idx], 0, sizeof(w->cargo_pods[pod_idx]));
        memset(shipment, 0, sizeof(*shipment));
        return 0;
    }
    player_ledger_force_debit_at(sp, origin, debt);
    contract_ownership_commit_staged_claim(
        ct, &staged_contract);
    sync_station_finished_inventory(origin, ct->commodity);
    sync_station_finished_inventory(origin, COMMODITY_FRAME);
    SIM_LOG("[delivery] player %d took shipment %u: %d %s %s -> %s debt %.0f\n",
            sp->id, shipment->shipment_id, moved,
            commodity_short_name(ct->commodity),
            origin->name, w->stations[ct->station_index].name, debt);
    return moved;
}

static contract_t *delivery_stage_contract_use_for_player(
    world_t *w,
    const server_player_t *sp,
    const delivery_shipment_t *shipment,
    contract_t *out_staged_claim) {
    if (!w || !sp || !shipment || !out_staged_claim)
        return NULL;
    int contract_index = shipment->contract_index;
    if (contract_index < 0 ||
        contract_index >= MAX_CONTRACTS) {
        return NULL;
    }
    contract_t *contract =
        &w->contracts[contract_index];
    if (!contract->active ||
        contract->action != CONTRACT_DELIVERY) {
        return NULL;
    }
    *out_staged_claim = *contract;
    if (!contract_ownership_try_claim_player(
            out_staged_claim, w, sp->id)) {
        return NULL;
    }
    return contract;
}

static float delivery_try_deliver_bound_cargo(world_t *w,
                                              server_player_t *sp,
                                              station_t *st,
                                              commodity_t filter) {
    if (!w || !sp || !st) return 0.0f;
    float payout = 0.0f;
    int station_idx = sp->current_station;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_player(
                shipment, w, sp->id)) {
            continue;
        }
        if (shipment->destination_station != (uint8_t)station_idx) continue;
        if (shipment->status != DELIVERY_SHIPMENT_PICKED_UP) continue;
        contract_t staged_claim = {0};
        contract_t *contract =
            delivery_stage_contract_use_for_player(
                w, sp, shipment, &staged_claim);
        if (!contract) continue;
        commodity_t c = (commodity_t)shipment->commodity;
        if (filter < COMMODITY_COUNT && filter != c) continue;
        uint16_t remaining = shipment->quantity_total > shipment->quantity_delivered
            ? (uint16_t)(shipment->quantity_total - shipment->quantity_delivered)
            : 0;
        if (remaining == 0) continue;
        int tow_slot = delivery_towed_pod_slot_for_shipment(w, sp, shipment);
        if (tow_slot < 0) continue;
        int pod_idx = sp->ship->towed_pods[tow_slot];
        if (pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &w->cargo_pods[pod_idx];
        if (pod->quantity != remaining) continue;

        float shipment_payout = 0.0f;
        bool ok = true;
        for (uint16_t unit_offset = 0; unit_offset < remaining;
             unit_offset++) {
            uint16_t cargo_idx =
                (uint16_t)(shipment->quantity_delivered + unit_offset);
            if (cargo_idx >= shipment->quantity_bound ||
                cargo_idx >= MAX_DELIVERY_BOUND_CARGO) {
                ok = false;
                break;
            }
            cargo_unit_t unit = shipment->cargo_units[cargo_idx];
            if (unit.commodity != (uint8_t)c) {
                ok = false;
                break;
            }
            float unit_pay = shipment->quantity_total > 0
                ? shipment->destination_payout / (float)shipment->quantity_total
                : 0.0f;
            shipment_payout += unit_pay;
        }
        uint8_t source_identity[32];
        uint8_t ledger_identity[32];
        ledger_earn_stage_t ledger_stage = {0};
        station_payout_stage_t payout_stage = {0};
        if (!ok || !isfinite(shipment_payout) ||
            shipment_payout <= FLOAT_EPSILON ||
            !delivery_shipment_source_identity(
                shipment, source_identity) ||
            !server_player_ledger_identity(sp, ledger_identity) ||
            !ledger_stage_earn_by_pubkey(
                st, ledger_identity, shipment_payout,
                &ledger_stage) ||
            station_payout_prepare(
                w, station_idx,
                STATION_PAYOUT_BOUND_FREIGHT,
                source_identity, ledger_identity,
                shipment_payout, &payout_stage) !=
                STATION_PAYOUT_PREPARE_READY ||
            !delivery_transfer_towed_pod_to_station_custody(
                w, sp, shipment, shipment->quantity_delivered,
                remaining, station_idx)) {
            continue;
        }
        if (!station_payout_commit(w, &payout_stage))
            continue;
        contract_ownership_commit_staged_claim(
            contract, &staged_claim);
        st->ledger[ledger_stage.index] = ledger_stage.row;
        st->ledger_count = ledger_stage.ledger_count;
        sp->ship->stat_credits_earned += shipment_payout;
        shipment->quantity_delivered =
            (uint16_t)(shipment->quantity_delivered + remaining);
        payout += shipment_payout;
        if (shipment->quantity_delivered >= shipment->quantity_total) {
            shipment->status = DELIVERY_SHIPMENT_DELIVERED;
            contract->quantity_needed = 0.0f;
            delivery_emit_receipt_memory(w, sp, st, shipment, shipment_payout);
            emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE,
                .player_id = sp->id,
                .contract_complete = {.action = CONTRACT_DELIVERY,
                    .corridor_paid = shipment->corridor_crossed}});
        }
    }
    if (payout > 0.01f) {
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_SELL, .player_id = sp->id,
            .sell = { .station = sp->current_station,
                      .grade = (uint8_t)MINING_GRADE_COMMON,
                      .base_cr = (int)lroundf(payout),
                      .bonus_cr = 0,
                      .by_contract = 1u }});
    }
    return payout;
}

static float delivery_try_black_market_sell(world_t *w, server_player_t *sp,
                                            station_t *st,
                                            commodity_t filter,
                                            mining_grade_t grade,
                                            bool single_unit) {
    if (!w || !sp || !st) return 0.0f;
    (void)grade;
    station_policy_refresh(st, sp->current_station, w->tick);
    if (!station_policy_accepts_contract_bound_cargo(st)) return 0.0f;

    float payout = 0.0f;
    bool sold_any = false;
    bool sold_bound_any = false;
    for (int si = 0; si < MAX_DELIVERY_SHIPMENTS; si++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[si];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_player(
                shipment, w, sp->id)) {
            continue;
        }
        if (shipment->status != DELIVERY_SHIPMENT_PICKED_UP) continue;
        contract_t staged_claim = {0};
        contract_t *contract =
            delivery_stage_contract_use_for_player(
                w, sp, shipment, &staged_claim);
        if (!contract) continue;
        commodity_t c = (commodity_t)shipment->commodity;
        if (filter < COMMODITY_COUNT && filter != c) continue;
        uint16_t remaining =
            shipment->quantity_total >
                shipment->quantity_delivered + shipment->quantity_black_market_sold
                ? (uint16_t)(shipment->quantity_total -
                             shipment->quantity_delivered -
                             shipment->quantity_black_market_sold)
                : 0;
        if (remaining == 0) continue;
        int tow_slot = delivery_towed_pod_slot_for_shipment(w, sp, shipment);
        if (tow_slot < 0) continue;
        int pod_idx = sp->ship->towed_pods[tow_slot];
        if (pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &w->cargo_pods[pod_idx];
        if (pod->quantity != remaining) continue;

        float shipment_payout = 0.0f;
        bool ok = true;
        uint16_t cargo_offset =
            (uint16_t)(shipment->quantity_delivered +
                       shipment->quantity_black_market_sold);
        for (uint16_t i = 0; i < remaining; i++) {
            uint16_t cargo_idx = (uint16_t)(shipment->quantity_delivered +
                                            shipment->quantity_black_market_sold +
                                            i);
            if (cargo_idx >= shipment->quantity_bound ||
                cargo_idx >= MAX_DELIVERY_BOUND_CARGO) {
                ok = false;
                break;
            }
            cargo_unit_t unit = shipment->cargo_units[cargo_idx];
            float unit_price = station_buy_price_unit(st, &unit);
            if (unit_price <= 0.0f)
                unit_price = station_buy_price(st, c);
            shipment_payout += unit_price * BLACK_MARKET_CARGO_MARKDOWN;
        }
        uint8_t source_identity[32];
        uint8_t ledger_identity[32];
        ledger_earn_stage_t ledger_stage = {0};
        station_payout_stage_t payout_stage = {0};
        if (!ok || !isfinite(shipment_payout) ||
            shipment_payout <= FLOAT_EPSILON ||
            !delivery_shipment_source_identity(
                shipment, source_identity) ||
            !server_player_ledger_identity(sp, ledger_identity) ||
            !ledger_stage_earn_by_pubkey(
                st, ledger_identity, shipment_payout,
                &ledger_stage) ||
            station_payout_prepare(
                w, sp->current_station,
                STATION_PAYOUT_BLACK_MARKET,
                source_identity, ledger_identity,
                shipment_payout, &payout_stage) !=
                STATION_PAYOUT_PREPARE_READY ||
            !delivery_transfer_towed_pod_to_station_custody(
                w, sp, shipment, cargo_offset, remaining,
                sp->current_station)) {
            continue;
        }
        if (!station_payout_commit(w, &payout_stage))
            continue;
        contract_ownership_commit_staged_claim(
            contract, &staged_claim);
        st->ledger[ledger_stage.index] = ledger_stage.row;
        st->ledger_count = ledger_stage.ledger_count;
        sp->ship->stat_credits_earned += shipment_payout;
        payout += shipment_payout;
        shipment->quantity_black_market_sold =
            (uint16_t)(shipment->quantity_black_market_sold + remaining);
        sold_any = true;
        sold_bound_any = true;
        if (shipment->quantity_black_market_sold +
                shipment->quantity_delivered >=
            shipment->quantity_total) {
            delivery_emit_default_memory(w, sp, st, shipment,
                                         shipment->destination_payout);
            shipment->status = DELIVERY_SHIPMENT_BLACK_MARKET_SOLD;
            contract->active = false;
        }
        if (single_unit && sold_bound_any) break;
    }
    if (payout > 0.01f) {
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_SELL, .player_id = sp->id,
            .sell = { .station = sp->current_station,
                      .grade = (uint8_t)MINING_GRADE_COMMON,
                      .base_cr = (int)lroundf(payout),
                      .bonus_cr = 0,
                      .by_contract = sold_bound_any ? 1u : 0u }});
    }
    if (sold_any) {
        SIM_LOG("[delivery] player %d black-market sold cargo for %.0f at %s\n",
                sp->id, payout, st->name);
    }
    return payout;
}

static void delivery_clear_origin_proofs(world_t *w, server_player_t *sp,
                                         int station_idx) {
    if (!w || !sp || station_idx < 0 || station_idx >= MAX_STATIONS) return;
    station_t *origin = &w->stations[station_idx];
    if (!station_exists(origin)) return;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (!delivery_ownership_matches_player(
                shipment, w, sp->id)) {
            continue;
        }
        if (shipment->origin_station != (uint8_t)station_idx) continue;
        if (shipment->status != DELIVERY_SHIPMENT_DELIVERED) continue;
        contract_t staged_claim = {0};
        contract_t *contract =
            delivery_stage_contract_use_for_player(
                w, sp, shipment, &staged_claim);
        if (!contract) continue;
        float credit = shipment->debt_principal +
                       shipment->origin_completion_credit;
        uint8_t source_identity[32];
        uint8_t ledger_identity[32];
        ledger_earn_stage_t ledger_stage = {0};
        station_payout_stage_t payout_stage = {0};
        if (!isfinite(credit) || credit <= FLOAT_EPSILON ||
            !delivery_shipment_source_identity(
                shipment, source_identity) ||
            !server_player_ledger_identity(sp, ledger_identity) ||
            !ledger_stage_earn_by_pubkey(
                origin, ledger_identity, credit,
                &ledger_stage) ||
            station_payout_prepare(
                w, station_idx,
                STATION_PAYOUT_BOUND_FREIGHT_ORIGIN,
                source_identity, ledger_identity, credit,
                &payout_stage) != STATION_PAYOUT_PREPARE_READY ||
            !station_payout_commit(w, &payout_stage)) {
            continue;
        }
        contract_ownership_commit_staged_claim(
            contract, &staged_claim);
        origin->ledger[ledger_stage.index] = ledger_stage.row;
        origin->ledger_count = ledger_stage.ledger_count;
        sp->ship->stat_credits_earned += credit;
        shipment->status = DELIVERY_SHIPMENT_CLEARED;
        contract->active = false;
        SIM_LOG("[delivery] player %d cleared shipment %u at %s for %.0f\n",
                sp->id, shipment->shipment_id, origin->name, credit);
    }
}

/* Only the authority knows the verified founder. Never broadcast a pilot's
 * key or rely on a reusable player slot to recognize a returning builder. */
static uint8_t corridor_pilot_site(const world_t *w, const server_player_t *sp,
                                   sim_event_t *report) {
    uint8_t founder[32];
    if (!server_player_copy_verified_pubkey(sp, founder)) return CORRIDOR_NO_SITE;
    if (report) {
        for (int i = 0; i < w->gull.count; i++)
            if (!memcmp(w->gull.pilots[i], founder, 32)) {
                report->operator_post.remembered = true;
                break;
            }
    }
    int site = -1;
    for (int i = SIGNAL_FIRST_OUTPOST_INDEX; i < MAX_STATIONS; i++) {
        const station_t *st = &w->stations[i];
        if (!station_exists(st) || memcmp(st->outpost_founder_pubkey, founder, 32)) continue;
        if (corridor_relay(w->stations, i)) return CORRIDOR_ONLINE;
        if ((st->planned || st->scaffold) &&
            (site < 0 || (st->scaffold && !w->stations[site].scaffold)) &&
            corridor_site(w->stations, st->pos, OUTPOST_SIGNAL_RANGE))
            site = i;
    }
    if (site < 0) return CORRIDOR_NO_SITE;
    if (report) {
        const station_t *st = &w->stations[site];
        report->operator_post.site_tag = (uint8_t)(site + 1);
        report->operator_post.frames_needed = (uint16_t)scaffold_units_total();
        report->operator_post.scaffold_placed = st->scaffold;
        if (st->scaffold)
            report->operator_post.frames_supplied = (uint16_t)scaffold_units_delivered(st);
    }
    return CORRIDOR_PLANNED;
}

static bool cargo_pod_manifest_origin_station(const cargo_pod_t *pod, int station_idx);

/* Kepler's press fills physical pods. A pilot need not wait for the
 * contract board to list a matching job to prove a paid crossing. */
static void corridor_observe_tows(world_t *w, const server_player_t *sp) {
    for (int t = 0; t < sp->ship->towed_pod_count && t < 10; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        const cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!pod->active || pod->shipment_id || cargo_pod_player_tractor(pod) != sp->id ||
            !corridor_in_lane(w->stations, pod->pos) ||
            !cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME) ||
            !cargo_pod_manifest_origin_station(pod, CORRIDOR_YARD)) continue;
        if (!cargo_pod_ordered_manifest_digest(pod, w->corridor_tows[idx].manifest)) continue;
        w->corridor_tows[idx].generation = w->cargo_pod_generation[idx];
        memcpy(w->corridor_tows[idx].pilot, sp->pubkey, 32);
    }
}

/* Stagger reports over a second. Reconstruct the pilot's guide after a
 * reconnect, cancelled blueprint or commissioning by another player. */
static void corridor_report(world_t *w, int slot) {
    const server_player_t *sp = &w->players[slot];
    if (w->tick % 120u != (uint32_t)slot || !sp->ship) return;
    const station_t *works = &w->stations[CORRIDOR_WORKS];
    float frames = station_inventory_amount(works, COMMODITY_FRAME) -
                   works->_physical_frame_shell_cache;
    int tug = UINT8_MAX;
    for (int i = 0; i < MAX_NPC_SHIPS; i++) {
        const npc_ship_t *npc = &w->npc_ships[i];
        if (npc->active && npc->role == NPC_ROLE_TOW &&
            npc->home_station == CORRIDOR_WORKS && npc->dest_station == CORRIDOR_WORKS &&
            npc->state == NPC_STATE_TRAVEL_TO_DEST && npc->ship &&
            npc->ship->manifest.count && npc->ship->manifest.units &&
            npc->ship->manifest.units[0].commodity == COMMODITY_FRAME &&
            npc->ship->manifest.units[0].origin_station == CORRIDOR_YARD) {
            tug = i;
            break;
        }
    }
    bool in_lane = !sp->docked && corridor_in_lane(w->stations, sp->ship->pos);
    sim_event_t report = {
        .type = SIM_EVENT_OPERATOR_POST, .player_id = slot,
        .operator_post = {
            .station = CORRIDOR_WORKS, .phase = CORRIDOR_REPORT,
            .npc = (uint8_t)tug, .flights = w->gull.flights,
            .frames = (uint8_t)clampf(frames, 0, UINT8_MAX),
            .in_lane = in_lane,
        },
    };
    uint8_t site = corridor_pilot_site(w, sp, &report);
    report.operator_post.site = site;
    if (in_lane && site == CORRIDOR_ONLINE) corridor_observe_tows(w, sp);
    /* A board index is local to the server. Send the moving obstruction's
     * position separately so late arrivals need no client-side slot lookup. */
    int k = tug < MAX_NPC_SHIPS ? w->npc_ships[tug].rescue_contract_tag - 1 : -1;
    const contract_t *ct = k >= 0 && k < MAX_CONTRACTS ? &w->contracts[k] : NULL;
    if (ct && ct->active && ct->action == CONTRACT_FRACTURE &&
        ct->rescue_tug_tag == tug + 1 && ct->target_index >= 0 &&
        ct->target_index < MAX_ASTEROIDS && contract_target_pub_is_set(ct) &&
        w->asteroids[ct->target_index].active &&
        contract_asteroid_target_matches(ct, &w->asteroids[ct->target_index]))
        report.operator_post.rescue_contract_tag = (uint8_t)(k + 1);
    emit_event(w, report);
    if (report.operator_post.rescue_contract_tag &&
        (contract_ownership_is_open(ct) || contract_ownership_matches_player(ct, w, slot))) {
        const asteroid_t *rock = &w->asteroids[ct->target_index];
        int level = 0;
        while (level < 3 && !mining_level_can_fracture_asteroid(level, rock)) level++;
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_OPERATOR_POST, .player_id = slot,
            .operator_post = {
                .station = CORRIDOR_WORKS, .phase = CORRIDOR_BEACON,
                .npc = (uint8_t)tug, .blocker = rock->pos,
                .laser_level = (uint8_t)level, .rescue_contract_tag = (uint8_t)(k + 1),
            },
        });
    }
}

static void step_delivery_shipments(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_DELIVERY_SHIPMENTS; i++) {
        delivery_shipment_t *shipment = &w->delivery_shipments[i];
        if (!shipment->active) continue;
        if (shipment->status != DELIVERY_SHIPMENT_PICKED_UP) continue;
        if (!delivery_ownership_is_valid(shipment) ||
            shipment->debtor_quarantine_record_id != 0) {
            continue;
        }
        if (shipment->due_tick != 0 && w->tick > shipment->due_tick) {
            actor_resolution_result_t debtor =
                world_resolve_actor_principal(
                    w, &shipment->debtor_principal);
            server_player_t *sp = NULL;
            if (shipment->debtor_principal.kind ==
                    ACTOR_PRINCIPAL_PLAYER &&
                debtor.slot >= 0 &&
                debtor.slot < MAX_PLAYERS &&
                server_player_is_gameplay_ready(
                    &w->players[debtor.slot])) {
                sp = &w->players[debtor.slot];
            }
            delivery_emit_default_memory(w, sp, NULL, shipment,
                                         shipment->destination_payout);
            shipment->status = DELIVERY_SHIPMENT_DEFAULTED;
            int ci = shipment->contract_index;
            if (ci >= 0 && ci < MAX_CONTRACTS &&
                w->contracts[ci].active &&
                w->contracts[ci].action == CONTRACT_DELIVERY) {
                w->contracts[ci].active = false;
            }
            continue;
        }
        if (shipment->debtor_principal.kind !=
                ACTOR_PRINCIPAL_PLAYER) {
            continue;
        }
        actor_resolution_result_t debtor =
            world_resolve_player_principal(
                w, &shipment->debtor_principal);
        if (debtor.slot < 0 || debtor.slot >= MAX_PLAYERS ||
            !server_player_is_gameplay_ready(
                &w->players[debtor.slot])) {
            continue;
        }
        if (!shipment->corridor_crossed &&
            shipment->origin_station == CORRIDOR_YARD &&
            shipment->destination_station == CORRIDOR_WORKS &&
            shipment->commodity == COMMODITY_FRAME) {
            const server_player_t *pilot = &w->players[debtor.slot];
            if (pilot->ship && !pilot->docked &&
                corridor_in_lane(w->stations, pilot->ship->pos)) {
                int tow = delivery_towed_pod_slot_for_shipment(w, pilot, shipment);
                if (tow >= 0) {
                    const cargo_pod_t *pod = &w->cargo_pods[pilot->ship->towed_pods[tow]];
                    if (cargo_pod_player_tractor(pod) == debtor.slot &&
                        corridor_in_lane(w->stations, pod->pos) &&
                        corridor_pilot_site(w, pilot, NULL) == CORRIDOR_ONLINE)
                        shipment->corridor_crossed = true;
                }
            }
        }
        if (!delivery_shipment_pod_active(w, shipment) &&
            shipment->quantity_delivered == 0) {
            delivery_emit_default_memory(
                w, &w->players[debtor.slot], NULL, shipment,
                                         shipment->destination_payout);
            shipment->status = DELIVERY_SHIPMENT_DEFAULTED;
            int ci = shipment->contract_index;
            if (ci >= 0 && ci < MAX_CONTRACTS &&
                w->contracts[ci].active &&
                w->contracts[ci].action == CONTRACT_DELIVERY) {
                w->contracts[ci].active = false;
            }
        }
    }
}

static float try_deliver_towed_fragments_to_contracts(world_t *w,
                                                      server_player_t *sp,
                                                      station_t *st,
                                                      commodity_t filter) {
    if (!w || !sp || !st) return 0.0f;
    if (sp->current_station < 0 || sp->current_station >= MAX_STATIONS)
        return 0.0f;

    float payout = 0.0f;
    for (int t = sp->ship->towed_count - 1; t >= 0; t--) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS || !w->asteroids[idx].active)
            continue;

        asteroid_t *a = &w->asteroids[idx];
        if (a->commodity >= COMMODITY_RAW_ORE_COUNT) continue;
        if (filter != COMMODITY_COUNT && filter != a->commodity) continue;

        int best_contract = -1;
        float best_price = 0.0f;
        contract_t best_staged_claim = {0};
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            contract_t *ct = &w->contracts[k];
            if (!ct->active || ct->action != CONTRACT_TRACTOR) continue;
            if (ct->station_index != sp->current_station) continue;
            if (!contract_fit_is_ok(contract_fit_fragment(ct, a))) continue;
            if (starter_refit_work_order_matches(ct)) continue;
            contract_t staged_claim = *ct;
            if (!contract_ownership_try_claim_player(
                    &staged_claim, w, sp->id)) {
                continue;
            }
            float price = contract_price(ct);
            if (best_contract < 0 || price > best_price) {
                best_contract = k;
                best_price = price;
                best_staged_claim = staged_claim;
            }
        }
        if (best_contract < 0) continue;

        contract_t *ct = &w->contracts[best_contract];
        mining_grade_t grade = (a->grade < (uint8_t)MINING_GRADE_COUNT)
            ? (mining_grade_t)a->grade
            : MINING_GRADE_COMMON;
        float ore_units = a->ore;
        if (ore_units <= 0.0f) continue;

        float ore_value = ore_units * best_price;
        float graded_value = ore_value * mining_payout_multiplier(grade);
        uint8_t ledger_identity[32];
        ledger_earn_stage_t ledger_stage = {0};
        float credited = 0.0f;
        station_payout_stage_t payout_stage = {0};
        uint8_t fragment_source[32];
        if (!server_player_ledger_identity(sp, ledger_identity) ||
            !fragment_payout_source_identity(a, fragment_source) ||
            !ledger_stage_supply_credit_by_pubkey(
                st, ledger_identity, graded_value,
                (uint32_t)lroundf(ore_units),
                (uint8_t)a->commodity, &ledger_stage,
                &credited) ||
            station_payout_prepare(
                w, sp->current_station,
                STATION_PAYOUT_CONTRACT_FRAGMENT,
                fragment_source, ledger_identity, credited,
                &payout_stage) != STATION_PAYOUT_PREPARE_READY ||
            !station_payout_commit(w, &payout_stage)) {
            continue;
        }

        contract_ownership_commit_staged_claim(
            ct, &best_staged_claim);
        st->_inventory_cache[a->commodity] += ore_units;
        if (st->_inventory_cache[a->commodity] > REFINERY_HOPPER_CAPACITY)
            st->_inventory_cache[a->commodity] = REFINERY_HOPPER_CAPACITY;
        st->ledger[ledger_stage.index] = ledger_stage.row;
        st->ledger_count = ledger_stage.ledger_count;
        sp->ship->stat_credits_earned += credited;
        payout += credited;

        ct->quantity_needed -= ore_units;
        if (ct->quantity_needed <= 0.01f) {
            ct->active = false;
            emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE,
                .contract_complete.action = CONTRACT_TRACTOR});
        }

        SIM_LOG("[sim] player %d loaded towed %s fragment (%.0f ore) for %.0f cr at %s\n",
                sp->id, commodity_short_name(a->commodity), ore_units,
                credited, st->name);
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_SELL, .player_id = sp->id,
            .sell = { .station = sp->current_station,
                      .grade = (uint8_t)grade,
                      .base_cr = (int)lroundf(ore_value),
                      .bonus_cr = (int)lroundf(graded_value - ore_value),
                      .by_contract = 1 }});

        world_asteroid_clear_tractor(w, idx);
        memset(a, 0, sizeof(*a));
        if (idx >= 0 && idx < MAX_ASTEROIDS)
            memset(&w->asteroid_origin[idx], 0, sizeof(w->asteroid_origin[idx]));
    }
    return payout;
}

/*
 * PRESENT converts a physical, station-origin pod into exact ship cargo with
 * a receipt naming the player's durable key. This is the matching destination
 * leg: receipt-trusted units may satisfy an ordinary TRACTOR contract. The
 * station-authored TRANSFER+TRADE append is committed before the allocation-
 * free cargo, contract, and local-ledger swap.
 */
enum { STARTER_REFIT_BATCH_MAX_UNITS = 8 };

/*
 * The onboarding order advertises one eight-unit bulk handoff. Prepare every
 * receipt, cargo-store mutation, and exact ledger row before issuing one
 * atomic 16-event TRANSFER+TRADE chain batch. Any preflight, allocation,
 * signing, ledger-capacity, or durable-append failure therefore leaves all
 * eight units, the quota, and the local balance untouched.
 *
 * Returns true when a complete marked batch was available and therefore
 * handled (successfully or inertly). A partial manifest returns false so
 * ordinary non-starter contracts may still be considered by the caller.
 */
static bool try_deliver_starter_refit_manifest_batch(
    world_t *w, server_player_t *sp, station_t *st,
    commodity_t filter, int max_units,
    const uint8_t player_identity[32],
    float *out_payout) {
    if (out_payout) *out_payout = 0.0f;
    if (!w || !sp || !sp->ship || !st ||
        !player_identity || !out_payout ||
        (filter < COMMODITY_COUNT &&
         filter != COMMODITY_FERRITE_INGOT)) {
        return false;
    }

    int contract_index = -1;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (w->contracts[i].active &&
            starter_refit_work_order_matches(
                &w->contracts[i]) &&
            contract_ownership_is_open(
                &w->contracts[i])) {
            contract_index = i;
            break;
        }
    }
    if (contract_index < 0) return false;

    const contract_t *contract =
        &w->contracts[contract_index];
    int needed = (int)ceilf(
        contract->quantity_needed - FLOAT_EPSILON);
    if (needed <= 0 ||
        needed > STARTER_REFIT_BATCH_MAX_UNITS ||
        max_units < needed ||
        sp->ship->manifest.count < (uint16_t)needed) {
        return false;
    }

    cargo_unit_t units[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    cargo_receipt_chain_t
        incoming[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    int64_t unit_payouts[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    int selected = 0;
    int64_t total_payout = 0;
    for (uint16_t unit_idx = 0;
         unit_idx < sp->ship->manifest.count &&
             selected < needed;
         unit_idx++) {
        const cargo_unit_t *unit =
            &sp->ship->manifest.units[unit_idx];
        const cargo_receipt_chain_t *chain =
            ship_receipt_chain_at(sp->ship, unit_idx);
        if (!contract_fit_is_ok(
                contract_fit_cargo_unit(
                    contract, unit)) ||
            !chain || chain->len == 0 ||
            chain->len >=
                CARGO_RECEIPT_CHAIN_MAX_LEN ||
            !ship_manifest_unit_trusted_at_station(
                w, sp->ship, unit_idx,
                sp->current_station)) {
            continue;
        }
        float value = contract_price(contract) *
            mining_payout_multiplier(
                (mining_grade_t)unit->grade);
        int64_t payout = (int64_t)llroundf(value);
        if (!isfinite(value) || payout <= 0 ||
            payout > (int64_t)LEDGER_FLOAT_LIMIT ||
            total_payout >
                (int64_t)LEDGER_FLOAT_LIMIT - payout) {
            return true;
        }
        units[selected] = *unit;
        incoming[selected] = *chain;
        unit_payouts[selected] = payout;
        total_payout += payout;
        selected++;
    }
    if (selected != needed) return false;

    ledger_earn_stage_t ledger_stage = {0};
    if (!ledger_stage_earn_by_pubkey(
            st, player_identity,
            (float)total_payout, &ledger_stage)) {
        return true;
    }
    station_payout_stage_t
        payout_stages[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    if ((uint32_t)needed > UINT32_MAX - w->payout_journal.count ||
        !station_payout_journal_reserve(
            w, w->payout_journal.count + (uint32_t)needed)) {
        return true;
    }
    for (int i = 0; i < needed; i++) {
        if (station_payout_prepare(
                w, sp->current_station,
                STATION_PAYOUT_CONTRACT_CARGO,
                units[i].pub, player_identity,
                (float)unit_payouts[i],
                &payout_stages[i]) !=
                STATION_PAYOUT_PREPARE_READY) {
            return true;
        }
        for (int prior = 0; prior < i; prior++) {
            if (memcmp(
                    payout_stages[prior].receipt.payout_id,
                    payout_stages[i].receipt.payout_id, 32) == 0) {
                return true;
            }
        }
    }

    chain_payload_transfer_t
        transfers[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    chain_payload_trade_t
        trades[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    cargo_receipt_t
        receipts[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    cargo_receipt_chain_t
        station_chains[STARTER_REFIT_BATCH_MAX_UNITS] = {0};
    chain_log_batch_event_t
        events[STARTER_REFIT_BATCH_MAX_UNITS * 2] = {0};
    size_t event_count = (size_t)needed * 2u;
    if (event_count > CHAIN_LOG_BATCH_MAX_EVENTS ||
        st->chain_event_count >
            UINT64_MAX - (uint64_t)event_count) {
        return true;
    }
    uint64_t first_event_id =
        st->chain_event_count + 1u;
    uint64_t epoch_ticks =
        (uint64_t)(w->time * 120.0);
    for (int i = 0; i < needed; i++) {
        cargo_receipt_transfer_link_t link =
            cargo_receipt_prepare_transfer_link(
                st, player_identity, units[i].pub,
                &incoming[i]);
        if (link.status !=
                CARGO_RECEIPT_TRANSFER_LINK_READY) {
            return true;
        }
        uint64_t transfer_event_id =
            first_event_id + (uint64_t)i * 2u;
        if (!cargo_receipt_issue(
                st, epoch_ticks, transfer_event_id,
                units[i].pub, st->station_pubkey,
                link.prev_receipt_hash,
                &receipts[i])) {
            return true;
        }

        memcpy(transfers[i].from_pubkey,
               player_identity, 32);
        memcpy(transfers[i].to_pubkey,
               st->station_pubkey, 32);
        memcpy(transfers[i].cargo_pub,
               units[i].pub, 32);
        transfers[i].kind = units[i].kind;
        trades[i].transfer_event_id =
            transfer_event_id;
        trades[i].ledger_delta_signed =
            unit_payouts[i];
        memcpy(trades[i].ledger_pubkey,
               player_identity, 32);
        events[i * 2] = (chain_log_batch_event_t){
            .type = CHAIN_EVT_TRANSFER,
            .payload = &transfers[i],
            .payload_len =
                (uint16_t)sizeof(transfers[i]),
        };
        events[i * 2 + 1] =
            (chain_log_batch_event_t){
                .type = CHAIN_EVT_TRADE,
                .payload = &trades[i],
                .payload_len =
                    (uint16_t)sizeof(trades[i]),
            };
        station_chains[i] = incoming[i];
        station_chains[i].links[
            station_chains[i].len++] =
                receipts[i];
    }

    cargo_store_t staged_ship = {0};
    cargo_store_t staged_station = {0};
    if (!cargo_store_clone(
            &staged_ship,
            &sp->ship->cargo_store) ||
        !cargo_store_clone(
            &staged_station,
            &st->cargo_store)) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return true;
    }
    for (int i = 0; i < needed; i++) {
        int staged_index = manifest_find(
            &staged_ship.manifest, units[i].pub);
        cargo_unit_t removed = {0};
        cargo_receipt_chain_t removed_chain = {0};
        if (staged_index < 0 ||
            !cargo_store_remove_with_chain(
                &staged_ship,
                (uint16_t)staged_index,
                &removed, &removed_chain) ||
            memcmp(&removed, &units[i],
                   sizeof(removed)) != 0 ||
            memcmp(&removed_chain, &incoming[i],
                   sizeof(removed_chain)) != 0 ||
            !cargo_store_push_with_chain(
                &staged_station, &units[i],
                &station_chains[i])) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            return true;
        }
    }

    chain_log_append_result_t appended =
        chain_log_emit_batch(
            w, st, events, event_count);
    if (appended.status != CHAIN_LOG_APPEND_OK) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return true;
    }
    /*
     * The general receipt-origin cache's fast append token represents one
     * transferred identity. This atomic batch transfers eight, so invalidate
     * it and let the next lookup rebuild from the now-durable chain.
     */
    cargo_receipt_origin_cache_reset();

    for (int i = 0; i < needed; i++) {
        if (!station_payout_commit(w, &payout_stages[i])) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            return true;
        }
    }

    cargo_store_cleanup(&sp->ship->cargo_store);
    sp->ship->cargo_store = staged_ship;
    memset(&staged_ship, 0, sizeof(staged_ship));
    cargo_store_cleanup(&st->cargo_store);
    st->cargo_store = staged_station;
    memset(&staged_station, 0,
           sizeof(staged_station));
    st->ledger[ledger_stage.index] =
        ledger_stage.row;
    st->ledger_count =
        ledger_stage.ledger_count;
    sp->ship->stat_credits_earned +=
        (float)total_payout;
    st->manifest_dirty = true;
    ship_finished_sync(
        sp->ship, COMMODITY_FERRITE_INGOT);
    sync_station_finished_inventory(
        st, COMMODITY_FERRITE_INGOT);

    contract_t *committed =
        &w->contracts[contract_index];
    committed->quantity_needed -=
        (float)needed;
    if (committed->quantity_needed <=
            FLOAT_EPSILON) {
        committed->quantity_needed = 0.0f;
        committed->active = false;
    }
    for (int i = 0; i < needed; i++) {
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_SELL,
            .player_id = sp->id,
            .sell = {
                .station = sp->current_station,
                .grade = units[i].grade,
                .base_cr = (int)unit_payouts[i],
                .bonus_cr = 0,
                .by_contract = 1u,
            },
        });
    }
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_CONTRACT_COMPLETE,
        .player_id = sp->id,
        .contract_complete = {
            .action = CONTRACT_TRACTOR,
        },
    });
    *out_payout = (float)total_payout;
    return true;
}

static float try_deliver_trusted_ship_manifest_to_contracts(
    world_t *w, server_player_t *sp, station_t *st,
    commodity_t filter, int max_units) {
    if (!w || !sp || !st || !sp->ship || max_units <= 0 ||
        sp->current_station < 0 ||
        sp->current_station >= MAX_STATIONS) {
        return 0.0f;
    }

    uint8_t player_identity[32];
    if (!server_player_copy_verified_pubkey(sp, player_identity))
        return 0.0f;
    if (!station_manifest_bootstrap(st) ||
        !ship_manifest_bootstrap(sp->ship)) {
        return 0.0f;
    }

    float starter_batch_payout = 0.0f;
    if (try_deliver_starter_refit_manifest_batch(
            w, sp, st, filter, max_units,
            player_identity,
            &starter_batch_payout)) {
        return starter_batch_payout;
    }

    float total = 0.0f;
    for (int delivered = 0; delivered < max_units; delivered++) {
        int best_unit = -1;
        int best_contract = -1;
        float best_value = 0.0f;
        contract_t best_staged_claim = {0};
        for (uint16_t unit_idx = 0;
             unit_idx < sp->ship->manifest.count; unit_idx++) {
            const cargo_unit_t *unit =
                &sp->ship->manifest.units[unit_idx];
            commodity_t commodity =
                (commodity_t)unit->commodity;
            if (!is_finished_good(commodity) ||
                (filter < COMMODITY_COUNT &&
                 filter != commodity) ||
                !ship_manifest_unit_trusted_at_station(
                    w, sp->ship, unit_idx,
                    sp->current_station)) {
                continue;
            }
            for (int contract_idx = 0;
                 contract_idx < MAX_CONTRACTS;
                 contract_idx++) {
                const contract_t *ct =
                    &w->contracts[contract_idx];
                if (!ct->active ||
                    ct->action != CONTRACT_TRACTOR ||
                    ct->station_index !=
                        (uint8_t)sp->current_station ||
                    ct->quantity_needed + FLOAT_EPSILON < 1.0f ||
                    !contract_fit_is_ok(
                        contract_fit_cargo_unit(ct, unit))) {
                    continue;
                }
                contract_t staged_claim = *ct;
                if (starter_refit_work_order_matches(ct)) {
                    continue;
                } else {
                    if (!contract_ownership_try_claim_player(
                            &staged_claim, w, sp->id)) {
                        continue;
                    }
                }
                float value = contract_price(ct) *
                    mining_payout_multiplier(
                        (mining_grade_t)unit->grade);
                if (value > best_value) {
                    best_value = value;
                    best_unit = (int)unit_idx;
                    best_contract = contract_idx;
                    best_staged_claim = staged_claim;
                }
            }
        }
        if (best_unit < 0 || best_contract < 0 ||
            !isfinite(best_value) ||
            best_value <= FLOAT_EPSILON) {
            break;
        }

        cargo_unit_t unit =
            sp->ship->manifest.units[best_unit];
        const cargo_receipt_chain_t *incoming_ptr =
            ship_receipt_chain_at(
                sp->ship, (uint16_t)best_unit);
        if (!incoming_ptr ||
            incoming_ptr->len == 0 ||
            incoming_ptr->len >=
                CARGO_RECEIPT_CHAIN_MAX_LEN) {
            break;
        }
        cargo_receipt_chain_t incoming = *incoming_ptr;
        int64_t payout = (int64_t)llroundf(best_value);
        if (payout <= 0 ||
            payout > (int64_t)LEDGER_FLOAT_LIMIT) {
            break;
        }
        ledger_earn_stage_t ledger_stage = {0};
        if (!ledger_stage_earn_by_pubkey(
                st, player_identity, (float)payout,
                &ledger_stage)) {
            break;
        }
        station_payout_stage_t payout_stage = {0};
        if (station_payout_prepare(
                w, sp->current_station,
                STATION_PAYOUT_CONTRACT_CARGO,
                unit.pub, player_identity, (float)payout,
                &payout_stage) != STATION_PAYOUT_PREPARE_READY) {
            break;
        }

        cargo_receipt_prepared_transfer_t prepared =
            cargo_receipt_prepare_transfer(
                w, sp->current_station,
                player_identity, st->station_pubkey,
                &unit, &incoming, true, payout,
                player_identity);
        if (prepared.link_status !=
                CARGO_RECEIPT_TRANSFER_LINK_READY ||
            prepared.preflight_status !=
                CHAIN_LOG_APPEND_OK) {
            break;
        }

        cargo_receipt_chain_t station_chain = incoming;
        station_chain.links[station_chain.len++] =
            prepared.receipt;
        cargo_store_t staged_ship = {0};
        cargo_store_t staged_station = {0};
        if (!cargo_store_clone(
                &staged_ship,
                &sp->ship->cargo_store) ||
            !cargo_store_clone(
                &staged_station,
                &st->cargo_store)) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            break;
        }
        cargo_unit_t removed = {0};
        cargo_receipt_chain_t removed_chain = {0};
        if (!cargo_store_remove_with_chain(
                &staged_ship, (uint16_t)best_unit,
                &removed, &removed_chain) ||
            memcmp(&removed, &unit, sizeof(unit)) != 0 ||
            memcmp(&removed_chain, &incoming,
                   sizeof(incoming)) != 0 ||
            !cargo_store_push_with_chain(
                &staged_station, &unit,
                &station_chain)) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            break;
        }

        chain_log_append_result_t appended =
            cargo_receipt_commit_prepared_transfer(
                w, &prepared);
        if (appended.status != CHAIN_LOG_APPEND_OK) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            break;
        }
        if (!station_payout_commit(w, &payout_stage)) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            break;
        }

        /*
         * Every potentially failing operation is complete once the receipt
         * append succeeds. Claim commit and the prepared state swaps below
         * are allocation-free, so an open contract cannot gain a receipt
         * without atomically gaining the same durable claimant.
         */
        contract_t *ct = &w->contracts[best_contract];
        contract_ownership_commit_staged_claim(
            ct, &best_staged_claim);
        cargo_store_cleanup(&sp->ship->cargo_store);
        sp->ship->cargo_store = staged_ship;
        memset(&staged_ship, 0, sizeof(staged_ship));
        cargo_store_cleanup(&st->cargo_store);
        st->cargo_store = staged_station;
        memset(&staged_station, 0,
               sizeof(staged_station));
        /*
         * ledger_stage was fully range-checked before the durable append.
         * These two bounded assignments are the infallible commit.
         */
        st->ledger[ledger_stage.index] =
            ledger_stage.row;
        st->ledger_count =
            ledger_stage.ledger_count;
        sp->ship->stat_credits_earned += (float)payout;
        st->manifest_dirty = true;
        ship_finished_sync(
            sp->ship, (commodity_t)unit.commodity);
        sync_station_finished_inventory(
            st, (commodity_t)unit.commodity);

        ct->quantity_needed -= 1.0f;
        bool complete =
            ct->quantity_needed <= FLOAT_EPSILON;
        if (complete) ct->active = false;
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_SELL,
            .player_id = sp->id,
            .sell = {
                .station = sp->current_station,
                .grade = unit.grade,
                .base_cr = (int)payout,
                .bonus_cr = 0,
                .by_contract = 1u,
            },
        });
        if (complete) {
            emit_event(w, (sim_event_t){
                .type =
                    SIM_EVENT_CONTRACT_COMPLETE,
                .player_id = sp->id,
                .contract_complete = {
                    .action = CONTRACT_TRACTOR,
                },
            });
        }
        total += (float)payout;
    }
    return total;
}

float server_deliver_trusted_manifest_contract_cargo(
    world_t *w, int player_idx, commodity_t filter,
    int max_units) {
    if (!w || player_idx < 0 ||
        player_idx >= MAX_PLAYERS) {
        return 0.0f;
    }
    server_player_t *sp = &w->players[player_idx];
    if (!sp->docked || sp->current_station < 0 ||
        sp->current_station >= MAX_STATIONS) {
        return 0.0f;
    }
    return try_deliver_trusted_ship_manifest_to_contracts(
        w, sp, &w->stations[sp->current_station],
        filter, max_units);
}

static void try_sell_station_cargo(world_t *w, server_player_t *sp) {
    station_t *st = &w->stations[sp->current_station];

    /* Pod economy: SELL is a physical handoff. This fallback handles
     * destination-bound freight pods, black-market freight pods, towed ore
     * fragments, and exact receipt-backed cargo previously PRESENTed from a
     * physical station-origin pod. */
    if (sp->input.service_sell_one) {
        commodity_t commodity = sp->input.service_sell_only;
        mining_grade_t grade  = sp->input.service_sell_grade;
        float delivery_payout =
            delivery_try_deliver_bound_cargo(w, sp, st, commodity);
        if (delivery_payout <= 0.01f)
            delivery_payout =
                try_deliver_trusted_ship_manifest_to_contracts(
                    w, sp, st, commodity, 1);
        if (delivery_payout <= 0.01f)
            (void)delivery_try_black_market_sell(
                w, sp, st, commodity, grade, true);
        sp->input.service_sell_only = COMMODITY_COUNT;
        sp->input.service_sell_grade = MINING_GRADE_COUNT;
        sp->input.service_sell_one = false;
        return;
    }

    /* Optional one-shot filter: if the client requested selective
     * delivery via NET_ACTION_DELIVER_COMMODITY, only commodities
     * matching `filter` are delivered. COMMODITY_COUNT lets the dock
     * choose the next accepted target. Ordinary pod cargo is handled
     * before this path and sells one whole pod per press. */
    commodity_t filter = sp->input.service_sell_only;

    float manifest_payout =
        try_deliver_trusted_ship_manifest_to_contracts(
            w, sp, st, filter, CARGO_POD_MANIFEST_CAP);
    (void)manifest_payout;

    float fragment_payout = try_deliver_towed_fragments_to_contracts(
        w, sp, st, filter);
    (void)fragment_payout;

    float delivery_payout = delivery_try_deliver_bound_cargo(w, sp, st, filter);
    (void)delivery_payout;

    float black_market_payout = delivery_try_black_market_sell(
        w, sp, st, filter, MINING_GRADE_COUNT, false);
    (void)black_market_payout;

    /* Clear the one-shot filter so the next plain SELL_CARGO press
     * resumes the default dock-selected behavior. */
    sp->input.service_sell_only = COMMODITY_COUNT;
    sp->input.service_sell_grade = MINING_GRADE_COUNT;
    sp->input.service_sell_one = false;
}

static void try_repair_ship(world_t *w, server_player_t *sp) {
    station_t *st = &w->stations[sp->current_station];
    /* Any dock can install kits — the kits themselves are the gate.
     * No kits in cargo or station inventory = hp_apply==0 below and
     * we early-return without charging anything. */
    float max_hull = ship_max_hull(sp->ship);
    float missing = fmaxf(0.0f, max_hull - sp->ship->hull);
    if (missing <= 0.0f) return;

    /* 1 kit = 1 HP. Source priority: ship cargo first (kits the player
     * brought along — already paid for), then station inventory at
     * station retail. Shipyards charge no labor (you paid station
     * retail already if buying here); any other dock charges
     * LABOR_FEE_PER_HP for the install. Partial repair is allowed if
     * neither source has enough kits. */
    int kits_in_cargo  = ship_finished_count(sp->ship, COMMODITY_REPAIR_KIT);
    int kits_at_station = station_finished_count(st, COMMODITY_REPAIR_KIT);
    int hp_needed       = (int)ceilf(missing);
    int hp_apply        = hp_needed;
    if (hp_apply > kits_in_cargo + kits_at_station)
        hp_apply = kits_in_cargo + kits_at_station;
    if (hp_apply <= 0) return;

    int from_cargo   = (hp_apply < kits_in_cargo) ? hp_apply : kits_in_cargo;
    int from_station = hp_apply - from_cargo;

    int drained_cargo = ship_finished_drain(sp->ship, COMMODITY_REPAIR_KIT, from_cargo);
    int drained_station = station_finished_drain(st, COMMODITY_REPAIR_KIT, from_station);
    int actual_apply = drained_cargo + drained_station;
    if (actual_apply <= 0) return;

    /* Cost = station retail on station-sourced kits + labor at non-shipyard. */
    float station_kit_cost = (float)drained_station
                           * station_sell_price(st, COMMODITY_REPAIR_KIT);
    bool is_shipyard = station_has_module(st, MODULE_SHIPYARD);
    float labor_cost = is_shipyard ? 0.0f : (float)actual_apply * LABOR_FEE_PER_HP;
    float cost = ceilf(station_kit_cost + labor_cost);
    if (cost > 0.0f) {
        if (server_player_can_use_pubkey_persistence(sp)) {
            ledger_force_debit_by_pubkey(st, sp->pubkey, cost, sp->ship);
        } else {
            ledger_force_debit(st, sp->session_token, cost, sp->ship);
        }
    }

    sp->ship->hull = fminf(max_hull, sp->ship->hull + (float)actual_apply);
    SIM_LOG("[sim] player %d repaired %d HP (%d cargo + %d station kits, %.0f cr)\n",
            sp->id, actual_apply, drained_cargo, drained_station, cost);
    emit_event(w, (sim_event_t){.type = SIM_EVENT_REPAIR, .player_id = sp->id});
}

static void try_apply_ship_upgrade(world_t *w, server_player_t *sp, ship_upgrade_t upgrade) {
    station_t *st = &w->stations[sp->current_station];
    /* Any dock installs the upgrade — the modules themselves are the
     * gate. No more FAB-module service requirement; the recipe input
     * (frame/laser/tractor) has to come from cargo or the dock's
     * inventory and that's what limits the action. Mirrors the
     * repair-kit "any dock" model from #373. */
    if (ship_upgrade_maxed(sp->ship, upgrade)) return;

    /* Real cost = the modules themselves (frames / lasers / tractors).
     * Cargo first; if short, dock fills the gap from station inventory
     * at retail price. No flat credit upgrade fee anymore — the credit
     * cost is purely the per-unit retail on dock-sourced units. Mirrors
     * try_repair_ship's cargo-first / dock-fallback pattern. */
    product_t required = upgrade_required_product(upgrade);
    commodity_t comm = (commodity_t)(COMMODITY_FRAME + required);
    int units_needed = (int)ceilf(upgrade_product_cost(sp->ship, upgrade));
    int in_cargo  = ship_finished_count(sp->ship, comm);
    int at_station = station_finished_count(st, comm);
    if (in_cargo + at_station < units_needed) return;

    int from_cargo   = (units_needed < in_cargo) ? units_needed : in_cargo;
    int from_station = units_needed - from_cargo;

    float credit_cost = upgrade_station_credit_cost(st, sp->ship, upgrade,
                                                    from_station);
    if (credit_cost > 0.0f) {
        bool can_afford = server_player_can_use_pubkey_persistence(sp) ?
            ledger_spend_by_pubkey(st, sp->pubkey, credit_cost, sp->ship) :
            ledger_spend(st, sp->session_token, credit_cost, sp->ship);
        if (!can_afford) return;
    }

    int drained_cargo = ship_finished_drain(sp->ship, comm, from_cargo);
    int drained_station = station_finished_drain(st, comm, from_station);
    if (drained_cargo + drained_station < units_needed) return;

    switch (upgrade) {
    case SHIP_UPGRADE_MINING:  sp->ship->mining_level++;  break;
    case SHIP_UPGRADE_HOLD:    sp->ship->hold_level++;    break;
    case SHIP_UPGRADE_TRACTOR: sp->ship->tractor_level++; break;
    default: break;
    }
    SIM_LOG("[sim] player %d upgraded %d to level %d (%d cargo + %d dock kits, %.0f cr)\n",
            sp->id, (int)upgrade, ship_upgrade_level(sp->ship, upgrade),
            drained_cargo, drained_station, credit_cost);
    emit_event(w, (sim_event_t){.type = SIM_EVENT_UPGRADE, .player_id = sp->id, .upgrade.upgrade = upgrade});
}

/* ================================================================== */
/* Per-player per-step functions                                      */
/* ================================================================== */

/* step_ship_rotation, step_ship_thrust, ship_boost_thrust_mult, and
 * step_ship_motion now live in server/sim_ship.c (shared between
 * player + future NPC controllers per #294 Slice 2). */

/* Boost hull drain: 0.02 HP/s baseline (near-free cruise), +1.4 HP/s per
 * unit of |turn_input|. Straight-line boost is barely noticeable (~1 HP
 * per 50s) so haulers with cargo aren't silently bled out. The turn
 * coefficient is preserved — combat maneuvering (yank + boost) still
 * costs ~1.5 HP/s. Silent drain (no DAMAGE event) — emitting one per
 * tick would spam screen-shake and damage audio. If the drain empties
 * the hull, route through emergency_recover_ship so the usual
 * death/respawn UX fires. */
static void step_ship_boost_drain(world_t *w, server_player_t *sp, float dt, bool boost, float turn_input) {
    if (w->player_only_mode || !boost || sp->ship->hull <= 0.0f) return;
    float turn_abs = turn_input < 0.0f ? -turn_input : turn_input;
    float drain = (0.02f + 1.4f * turn_abs) * dt;
    sp->ship->hull = fmaxf(0.0f, sp->ship->hull - drain);
    if (sp->ship->hull <= 0.01f) emergency_recover_ship(w, sp);
}

/* step_ship_motion moved to server/sim_ship.c (#294 Slice 2). */

/* Resolve ship vs station using shared geometry emitter. */
static bool ship_near_station_collision_envelope(const server_player_t *sp,
                                                 const station_t *st) {
    float ship_r = ship_hull_def(sp->ship)->ship_radius;
    float reach = station_collision_envelope_radius(st) + ship_r;
    return v2_dist_sq(sp->ship->pos, st->pos) <= reach * reach;
}

static void resolve_module_collisions(world_t *w, server_player_t *sp,
                                      const station_t *st,
                                      int *collision_count) {
    station_geom_t geom;
    station_build_geom(st, &geom);

    /* Module circles */
    for (int i = 0; i < geom.circle_count; i++)
        resolve_ship_circle(w, sp, geom.circles[i].center,
                            geom.circles[i].radius, collision_count);

    for (int ci = 0; ci < geom.corridor_count; ci++)
        resolve_ship_corridor(w, sp, &geom.corridors[ci]);
}

static bool is_already_towed(world_t *w, const server_player_t *sp,
                             int asteroid_idx);

static void resolve_world_collisions(world_t *w, server_player_t *sp) {
    int collision_count = 0;
    for (int i = 0; i < MAX_STATIONS; i++) {
        if (!station_collides(&w->stations[i])) continue;
        if (!ship_near_station_collision_envelope(sp, &w->stations[i])) continue;
        /* Skip collision with docking target during approach lerp */
        if (sp->docking_approach && i == sp->nearby_station) continue;
        resolve_module_collisions(w, sp, &w->stations[i],
                                  &collision_count);
    }
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        /* Run the full resolver for every active asteroid — fragments
         * (whether free-drifting, tractored by another player, or
         * whiplashed loose) all collide and damage. The resolver gates
         * damage on closing relative velocity + threshold, so a parked
         * fragment drifting alongside a ship still resolves to zero
         * damage; a tractored fragment dragged INTO a third ship hits
         * normally. The owner's own tow doesn't self-damage thanks to
         * the session-token check in resolve_ship_asteroid_collision. */
        resolve_ship_asteroid_collision(w, sp, &w->asteroids[i],
                                        &collision_count);
    }
    /* Crush: pinched between 3+ bodies simultaneously (2 adjacent modules
     * on the same ring is normal, only crush when truly trapped) */
    if (!w->player_only_mode && !sp->docked && collision_count >= 3) {
        float crush = (float)(collision_count - 2) * 2.0f;
        apply_ship_damage(w, sp, crush);
    }
}


/* Module-based docking: each MODULE_DOCK provides 3 berth slots spread
 * around the dock module (center, left, right of the outward offset).
 * dock_berth = dock_module_index * BERTHS_PER_DOCK + sub_slot. */
#define DOCK_BERTH_SPREAD 28.0f    /* tangential spread between sub-berths */
#define BERTHS_PER_DOCK 3          /* berths per MODULE_DOCK */
#define DOCK_SNAP_DISTANCE 30.0f   /* snap-to-docked threshold */

static int dock_berth_index(int berth) {
    return berth >= 0 ? berth : 0;
}

static float dock_fallback_radial_angle(int berth) {
    int lane = dock_berth_index(berth) % 8;
    return -PI_F * 0.5f + (float)lane * (TWO_PI_F / 8.0f);
}

static float dock_fallback_radius(const station_t *st) {
    if (!st) return DOCK_BERTH_OFFSET;
    float r = st->dock_radius;
    if (!isfinite(r) || r < st->radius)
        r = st->radius;
    if (!isfinite(r) || r < 0.0f)
        r = 0.0f;
    return r + DOCK_BERTH_OFFSET;
}

static vec2 dock_fallback_berth_pos(const station_t *st, int berth) {
    if (!st) return v2(0.0f, 0.0f);
    float angle = dock_fallback_radial_angle(berth);
    return v2_add(st->pos, v2_scale(v2_from_angle(angle), dock_fallback_radius(st)));
}

static bool dock_berth_position_is_valid(const station_t *st, vec2 pos) {
    if (!st) return false;
    if (!isfinite(pos.x) || !isfinite(pos.y)) return false;
    float min_r = st->radius + 1.0f;
    if (!isfinite(min_r) || min_r < 1.0f)
        min_r = 1.0f;
    return v2_dist_sq(pos, st->pos) >= min_r * min_r;
}

/* Count dock modules on a station */
static int station_dock_count(const station_t *st) {
    int count = 0;
    for (int i = 0; i < st->module_count; i++)
        if (st->modules[i].type == MODULE_DOCK && !st->modules[i].scaffold) count++;
    return count;
}

/* Total berth slots across all dock modules */
static int station_berth_count(const station_t *st) {
    return station_dock_count(st) * BERTHS_PER_DOCK;
}

/* Get the i-th dock module index */
static int station_dock_module(const station_t *st, int dock_index) {
    int count = 0;
    for (int i = 0; i < st->module_count; i++) {
        if (st->modules[i].type == MODULE_DOCK && !st->modules[i].scaffold) {
            if (count == dock_index) return i;
            count++;
        }
    }
    return -1;
}

/* Dock berth position: 0=outward end, 1=left side, 2=right side.
 * End berth is past the dock, side berths flank the module. */
static vec2 dock_berth_pos(const station_t *st, int berth) {
    if (!st) return v2(0.0f, 0.0f);
    int normalized = dock_berth_index(berth);
    int dock_idx = normalized / BERTHS_PER_DOCK;
    int sub = normalized % BERTHS_PER_DOCK;
    int mi = station_dock_module(st, dock_idx);
    if (mi < 0) return dock_fallback_berth_pos(st, berth);
    int ring = st->modules[mi].ring;
    int slot = st->modules[mi].slot;
    if (ring < 1 || ring > STATION_NUM_RINGS ||
        STATION_RING_SLOTS[ring] <= 0) {
        return dock_fallback_berth_pos(st, berth);
    }
    vec2 mod_pos = module_world_pos_ring(st, ring, slot);
    float angle = module_angle_ring(st, ring, slot);
    vec2 radial = v2_from_angle(angle);  /* center → module (outward) */
    /* U-shape: berths on 3 sides of the dock, open on the corridor side.
     * Corridor connects toward higher slots, so U opens toward lower slots. */
    int slots = STATION_RING_SLOTS[ring];
    float slot_arc = TWO_PI_F / (float)slots;
    /* Gap direction: negative tangent (toward lower slot / gap) */
    float gap_angle = angle - slot_arc * 0.5f;
    vec2 gap_dir = v2_from_angle(gap_angle);
    vec2 gap_tangent = v2(-gap_dir.y, gap_dir.x); /* not used but clarifies intent */
    (void)gap_tangent;
    vec2 pos;
    if (station_has_refinery_cluster(st) && ring == 1 && slot == 0) {
        vec2 tangent = v2(-radial.y, radial.x);
        float spread = sub == 1 ? -DOCK_BERTH_OFFSET : (sub == 2 ? DOCK_BERTH_OFFSET : 0);
        return v2_add(mod_pos, v2_add(v2_scale(radial, DOCK_BERTH_OFFSET), v2_scale(tangent, spread)));
    }
    if (sub == 0) {
        /* Outward berth: radially away from center */
        pos = v2_add(mod_pos, v2_scale(radial, DOCK_BERTH_OFFSET));
    } else if (sub == 1) {
        /* Inward berth: radially toward center */
        pos = v2_add(mod_pos, v2_scale(radial, -DOCK_BERTH_OFFSET));
    } else {
        /* Gap-side berth: tangentially toward the ring gap */
        vec2 gap_tangent_dir = v2(-radial.y, radial.x);
        /* Dock at slot 0: gap is at negative tangent; higher slots: positive */
        float dir = (slot == 0) ? -1.0f : 1.0f;
        pos = v2_add(mod_pos, v2_scale(gap_tangent_dir, dir * DOCK_BERTH_OFFSET));
    }
    if (!dock_berth_position_is_valid(st, pos))
        return dock_fallback_berth_pos(st, berth);
    return pos;
}

/* Dock berth angle: face toward the dock module */
static float dock_berth_angle(const station_t *st, int berth) {
    if (!st) return 0.0f;
    int normalized = dock_berth_index(berth);
    int dock_idx = normalized / BERTHS_PER_DOCK;
    int sub = normalized % BERTHS_PER_DOCK;
    int mi = station_dock_module(st, dock_idx);
    if (mi < 0) return dock_fallback_radial_angle(berth) + PI_F;
    int ring = st->modules[mi].ring;
    int slot = st->modules[mi].slot;
    if (ring < 1 || ring > STATION_NUM_RINGS ||
        STATION_RING_SLOTS[ring] <= 0) {
        return dock_fallback_radial_angle(berth) + PI_F;
    }
    float angle = module_angle_ring(st, ring, slot);
    if (sub == 0) return angle + PI_F;       /* outward: face inward */
    if (sub == 1) return angle;              /* inward: face outward */
    /* Gap-side: face toward dock along tangent */
    float dir = (slot == 0) ? 1.0f : -1.0f;
    float tang_angle = angle + PI_F * 0.5f * dir;
    return tang_angle;
}

/* Find the best (closest, unoccupied) berth slot */
static int find_best_berth(const world_t *w, const station_t *st, int station_idx, vec2 ship_pos) {
    int total = station_berth_count(st);
    if (total == 0) return 0;
    int best = 0;
    float best_d = 1e18f;
    for (int s = 0; s < total; s++) {
        vec2 bp = dock_berth_pos(st, s);
        float d = v2_dist_sq(ship_pos, bp);
        bool occupied = false;
        for (int p = 0; w && p < MAX_PLAYERS; p++) {
            if (!server_player_is_gameplay_ready(&w->players[p]) ||
                !w->players[p].docked) continue;
            if (w->players[p].current_station != station_idx) continue;
            if (w->players[p].dock_berth == s) { occupied = true; break; }
        }
        if (!occupied && d < best_d) { best_d = d; best = s; }
    }
    return best;
}

static void update_docking_state(world_t *w, server_player_t *sp, float dt) {
    if (sp->docked) {
        sp->in_dock_range = true;
        sp->nearby_station = sp->current_station;
        /* Hold ship at dock module berth — rotates with the ring */
        sp->ship->pos = dock_berth_pos(&w->stations[sp->current_station], sp->dock_berth);
        sp->ship->angle = dock_berth_angle(&w->stations[sp->current_station], sp->dock_berth);
        sp->ship->vel = v2(0.0f, 0.0f);
        /* No passive heal: all repair goes through kits via try_repair_ship.
         * Press R to spend kits + credits, or carry kits in cargo and let
         * the autopilot trigger the repair on dock. */
        return;
    }

    /* Find nearest station with a dock module within approach range.
     * Distance measured to station CENTER (core), not to rotating module. */
    float best_d = 1e18f;
    sp->nearby_station = -1;
    for (int i = 0; i < MAX_STATIONS; i++) {
        const station_t *st = &w->stations[i];
        if (!station_exists(st)) continue;
        if (!station_has_module(st, MODULE_DOCK)) continue;
        float d_sq = v2_dist_sq(sp->ship->pos, st->pos);
        if (d_sq > station_dock_range_sq(st)) continue;
        if (d_sq < best_d) {
            best_d = d_sq;
            sp->nearby_station = i;
        }
    }
    sp->in_dock_range = sp->nearby_station >= 0;

    /* Cancel approach if out of range */
    if (!sp->in_dock_range) sp->docking_approach = false;

    /* Docking approach: decelerate and glide toward locked berth */
    if (sp->docking_approach && sp->in_dock_range) {
        const station_t *dock_st = &w->stations[sp->nearby_station];
        vec2 target = dock_berth_pos(dock_st, sp->dock_berth);
        float dist = v2_len(v2_sub(target, sp->ship->pos));

        /* Decelerate: approach speed scales with distance for smooth arrival */
        float approach_speed = fminf(160.0f, 40.0f + dist * 0.8f);
        float damping = 1.0f / (1.0f + 8.0f * dt);
        sp->ship->vel = v2_scale(sp->ship->vel, damping);
        float step = fminf(approach_speed * dt, dist);
        if (dist > 0.5f) {
            vec2 dir = v2_scale(v2_sub(target, sp->ship->pos), step / dist);
            sp->ship->pos = v2_add(sp->ship->pos, dir);
        }

        /* Rotate toward berth angle */
        float desired = dock_berth_angle(dock_st, sp->dock_berth);
        float rot_speed = fminf(8.0f, 3.0f + (1.0f - fminf(dist, 100.0f) / 100.0f) * 5.0f);
        sp->ship->angle = wrap_angle(sp->ship->angle + wrap_angle(desired - sp->ship->angle) * rot_speed * dt);

        /* Snap when close — berth was locked at approach start */
        if (dist < 20.0f) {
            dock_ship(w, sp);
            sp->docking_approach = false;
        }
    }
}

static void update_targeting_state(world_t *w, server_player_t *sp, vec2 forward) {
    vec2 muzzle = ship_muzzle(sp->ship->pos, sp->ship->angle, sp->ship);
    /* Prefer client's mining target hint if valid, in range, and in front.
     * Server re-validates: must be active, minable, within mining range,
     * and inside the forward cone. Prevents desynced hints from steering. */
    int hint = sp->input.mining_target_hint;
    if (hint >= 0 && hint < MAX_ASTEROIDS && w->asteroids[hint].active
        && !asteroid_is_collectible(&w->asteroids[hint])) {
        const asteroid_t *a = &w->asteroids[hint];
        float d_sq = v2_dist_sq(muzzle, a->pos);
        float max_r = MINING_RANGE + a->radius + 12.0f;
        if (d_sq <= max_r * max_r && hinted_target_in_mining_cone(muzzle, forward, a)) {
            sp->hover_asteroid = hint;
            return;
        }
    }
    sp->hover_asteroid = sim_find_mining_target(w, muzzle, forward, sp->ship->mining_level);
}

/* Check if a fragment is already towed by this player */
static bool is_already_towed(world_t *w, const server_player_t *sp,
                             int asteroid_idx) {
    return sp && ship_towed_fragment_slot(w, sp->ship_ref, asteroid_idx) >= 0;
}

static commodity_t autopilot_tow_collection_filter(const world_t *w,
                                                   const server_player_t *sp) {
    if (!w || !sp || sp->autopilot_mode == 0)
        return COMMODITY_COUNT;

    for (int t = 0; t < sp->ship->towed_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        const asteroid_t *a = &w->asteroids[idx];
        if (!a->active || a->commodity >= COMMODITY_RAW_ORE_COUNT) continue;
        return a->commodity;
    }

    if (sp->autopilot_state == AUTOPILOT_STEP_FLY_TO_TARGET ||
        sp->autopilot_state == AUTOPILOT_STEP_MINE ||
        sp->autopilot_state == AUTOPILOT_STEP_COLLECT) {
        int idx = sp->autopilot_target;
        if (idx >= 0 && idx < MAX_ASTEROIDS) {
            const asteroid_t *a = &w->asteroids[idx];
            if (a->active && a->commodity < COMMODITY_RAW_ORE_COUNT)
                return a->commodity;
        }
    }

    return COMMODITY_COUNT;
}

/* ---- Unified rubber-band physics ----
 *
 * One model for all towed rocks regardless of whether the player is
 * holding the tractor. Hooke's law:
 *
 *   stretch = max(0, |ship - rock| - REST_LEN)
 *   F_spring = K * stretch * dir_rock_to_ship    (pulls rock toward ship)
 *   F_damp   = D * dot(rel_vel, dir) * dir       (kills oscillation)
 *
 * The active-tractor flag (sp->ship->tractor_active) only enables the
 * GRAB step (auto-attach a new fragment). Once attached, the band
 * physics runs every tick. No artificial "two-zone" force, no hard
 * brake — rocks naturally trail at REST_LEN while the ship cruises,
 * and stretch when the ship accelerates away.
 *
 * Constants live in sim_ship.h so player ships and NPC miner ships use
 * the same tow primitive. Tuned so:
 *   - 100 u stretch ≈ a noticeable tug (~3 HP/s of ship drag at full load)
 *   - 200 u stretch ≈ near-elastic-limit, hauling feels heavy
 *   - tractor_range * 1.5 ≈ snap-out (band breaks). */
static void apply_band_force(server_player_t *sp, asteroid_t *a, float dt) {
    ship_apply_fragment_tow(sp->ship, a, dt);
}

static void resolve_towed_body_ship_overlap(const ship_t *ship, vec2 *pos,
                                            vec2 *vel, float body_radius,
                                            float clearance) {
    if (!ship || !pos || !vel) return;
    float ship_r = ship_hull_def(ship)->ship_radius;
    float min_d = body_radius + ship_r + clearance;
    vec2 ship_to_body = v2_sub(*pos, ship->pos);
    float ds = v2_len_sq(ship_to_body);
    if (ds >= min_d * min_d) return;

    float dd = 0.0f;
    vec2 n = ship_forward(ship->angle);
    if (ds > 0.1f) {
        dd = fixp_sqrtf(ds);
        n = v2_scale(ship_to_body, 1.0f / dd);
    }
    *pos = v2_add(*pos, v2_scale(n, min_d - dd));

    float closing = v2_dot(v2_sub(*vel, ship->vel), n);
    if (closing < 0.0f)
        *vel = v2_sub(*vel, v2_scale(n, closing));
}

/* Pick the closest signal-providing station to a position, or -1 if no
 * station's signal range covers that point. Used to attribute
 * fragment-lifecycle chain events to a witnessing station — the chain
 * log is per-station, so events without a witness can't be recorded.
 * Same shape as the rock_destroy witness picker in sim_asteroid.c. */
static int chain_pick_witness(const world_t *w, vec2 pos) {
    int witness = -1;
    float best_d2 = 0.0f;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_provides_signal(st)) continue;
        float sr = st->signal_range;
        float d2 = v2_dist_sq(pos, st->pos);
        if (d2 <= sr * sr && (witness < 0 || d2 < best_d2)) {
            witness = s;
            best_d2 = d2;
        }
    }
    return witness;
}

/* Sim tick at sub-tick precision rolled up to a 64-bit value the chain
 * log can record. Mirrors the convention used in chain_log_emit's
 * `epoch` field (sim ticks at 120 Hz). */
static uint64_t chain_epoch_tick(const world_t *w) {
    return (uint64_t)(w->time * 120.0);
}

/* Emit EVT_FRAGMENT_TOW for the witnessing station closest to the
 * fragment. Silently skips if no station has the position in signal
 * range — in-the-void tow events fall outside any chain. Same
 * fail-quiet semantics as EVT_ROCK_DESTROY. */
static void emit_fragment_tow_event(world_t *w, const asteroid_t *a,
                                    const server_player_t *sp) {
    int witness = chain_pick_witness(w, a->pos);
    if (witness < 0) return;
    chain_payload_fragment_tow_t payload = {0};
    memcpy(payload.fragment_pub, a->fragment_pub, 32);
    if (sp && sp->session_ready) {
        (void)server_player_copy_verified_pubkey(
            sp, payload.tower_player_pub);
    }
    payload.epoch_tick = chain_epoch_tick(w);
    (void)cargo_receipt_append_mining_event(
        w, &w->stations[witness], CHAIN_EVT_FRAGMENT_TOW,
        &payload, (uint16_t)sizeof(payload));
}

/* Emit EVT_FRAGMENT_RELEASE — tow ended without a smelt. Reason
 * captures whether the asteroid was destroyed mid-tow, the band
 * snapped, or the player manually released (which includes the PvP
 * fling at high stretch — same code path either way). */
static void emit_fragment_release_event(world_t *w, const asteroid_t *a,
                                        const server_player_t *sp,
                                        fragment_release_reason_t reason) {
    int witness = chain_pick_witness(w, a->pos);
    if (witness < 0) return;
    chain_payload_fragment_release_t payload = {0};
    memcpy(payload.fragment_pub, a->fragment_pub, 32);
    if (sp && sp->session_ready) {
        (void)server_player_copy_verified_pubkey(
            sp, payload.tower_player_pub);
    }
    payload.epoch_tick = chain_epoch_tick(w);
    payload.reason = (uint8_t)reason;
    (void)cargo_receipt_append_mining_event(
        w, &w->stations[witness], CHAIN_EVT_FRAGMENT_RELEASE,
        &payload, (uint16_t)sizeof(payload));
}

static bool tow_overstretched(const ship_t *ship, vec2 pos) {
    float limit = ship_tractor_range(ship) * 1.5f;
    return v2_dist_sq(ship->pos, pos) > limit * limit;
}

static void drop_overstretched_tows(world_t *w, server_player_t *sp) {
    int player_idx = player_slot_for_ptr(w, sp);
    /* Walk backward so removal-by-swap doesn't skip elements. */
    for (int t = sp->ship->towed_count - 1; t >= 0; t--) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS || !w->asteroids[idx].active)
            continue;
        asteroid_t *a = &w->asteroids[idx];
        if (asteroid_tractor_player(a) != player_idx) continue;
        if (tow_overstretched(sp->ship, a->pos)) {
            emit_fragment_release_event(w, a, sp, FRAGMENT_RELEASE_BAND_SNAP);
            (void)player_detach_fragment(w, sp, idx);
        }
    }
    for (int t = sp->ship->towed_pod_count - 1; t >= 0; t--) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS || !w->cargo_pods[idx].active)
            continue;
        if (tow_overstretched(sp->ship, w->cargo_pods[idx].pos))
            (void)player_detach_cargo_pod(w, sp, idx);
    }
}

static void resolve_towed_fragment_neighbors(world_t *w,
                                             const ship_t *ship,
                                             int tow_slot,
                                             asteroid_t *a) {
    if (!w || !ship || !a) return;

    /* Fragment-fragment separation: towed rocks push apart so they
     * settle into a constellation around the ship instead of stacking.
     * Keep this shared between server authority and client prediction so
     * rock clusters do not need correction packets to unwind overlaps. */
    for (int u = tow_slot + 1; u < ship->towed_count; u++) {
        int uidx = ship->towed_fragments[u];
        if (uidx < 0 || uidx >= MAX_ASTEROIDS ||
            !w->asteroids[uidx].active) {
            continue;
        }
        asteroid_t *b = &w->asteroids[uidx];
        if (w->player_only_mode && tow_overstretched(ship, b->pos)) continue;
        float sep = a->radius + b->radius + 2.0f;
        vec2 ab = v2_sub(b->pos, a->pos);
        float ab_sq = v2_len_sq(ab);
        if (ab_sq < sep * sep && ab_sq > 0.1f) {
            float abd = fixp_sqrtf(ab_sq);
            float overlap = (sep - abd) * 0.5f;
            vec2 n = v2_scale(ab, 1.0f / abd);
            vec2 separation = v2_scale(n, overlap);
            a->pos = v2_sub(a->pos, separation);
            b->pos = v2_add(b->pos, separation);
            /* Contact velocity uses a unit normal. Penetration depth only
             * moves the bodies apart; it must not amplify their impulse. */
            float closing = v2_dot(v2_sub(b->vel, a->vel), n);
            if (closing < 0.0f) {
                vec2 impulse = v2_scale(n, -closing * 0.5f);
                a->vel = v2_sub(a->vel, impulse);
                b->vel = v2_add(b->vel, impulse);
            }
        }
    }
}

static void step_towed_fragment_forces(world_t *w, server_player_t *sp, float dt) {
    for (int t = 0; t < sp->ship->towed_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS || !w->asteroids[idx].active)
            continue;
        asteroid_t *a = &w->asteroids[idx];
        int player_idx = player_slot_for_ptr(w, sp);
        if (asteroid_tractor_player(a) != player_idx) continue;
        apply_band_force(sp, a, dt);
        if (sp->ship->tractor_active) sp->tractor_fragments++;

        resolve_towed_body_ship_overlap(sp->ship, &a->pos, &a->vel,
                                        a->radius, 4.0f);

        if (sp->ship->tractor_active)
            resolve_towed_fragment_neighbors(w, sp->ship, t, a);
    }
}

static void step_fragment_collection(world_t *w, server_player_t *sp, float dt, bool fresh_press) {
    float nearby_sq = FRAGMENT_NEARBY_RANGE * FRAGMENT_NEARBY_RANGE;
    float tr = ship_tractor_range(sp->ship);
    float tr_sq = tr * tr;
    sp->nearby_fragments = 0;
    sp->tractor_fragments = 0;

    step_towed_fragment_forces(w, sp, dt);

    commodity_t tow_filter = autopilot_tow_collection_filter(w, sp);
    /* Use nearby range (the larger of the two) for the broad check */
    float broad_sq = (nearby_sq > tr_sq) ? nearby_sq : tr_sq;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        asteroid_t *a = &w->asteroids[i];
        if (!a->active || a->tier != ASTEROID_TIER_S) continue;
        if (tow_filter != COMMODITY_COUNT && a->commodity != tow_filter) continue;
        /* Cheap axis-aligned pre-check before expensive distance calc */
        float dx = sp->ship->pos.x - a->pos.x;
        float dy = sp->ship->pos.y - a->pos.y;
        if (dx * dx > broad_sq || dy * dy > broad_sq) continue;
        if (is_already_towed(w, sp, i) || asteroid_has_tractor(a)) continue;
        bool reclaim = a->smelt_progress > 0.0f;
        if (reclaim && (!fresh_press || a->smelt_progress <= 1.0f / 255.0f ||
                        sp->autopilot_mode != 0 || world_ship_birth_fragment_reserved(w, i))) continue;
        float d_sq = dx * dx + dy * dy;
        if (d_sq <= nearby_sq) sp->nearby_fragments++;
        if (d_sq <= tr_sq) {
            sp->tractor_fragments++;
            /* Instant grab: tractor pulse snaps fragments to tow chain.
             * No drift phase — if it's in range and there's room, grab it.
             * The fracture claim window owns rarity; tow ownership only
             * matters for the later smelt-time payout split. */
            if (player_attach_fragment(w, sp, i)) {
                a->last_towed_by = (int8_t)sp->id;
                if (sp->session_ready)
                    memcpy(a->last_towed_token, sp->session_token,
                           sizeof(a->last_towed_token));
                if (!reclaim) sp->ship->stat_ore_mined += a->ore;
                emit_event(w, (sim_event_t){.type = SIM_EVENT_PICKUP, .player_id = sp->id,
                                            .pickup = {.ore = a->ore, .fragments = 1}});
                /* Layer C of #479: chain-log the start of this tow so
                 * heritage queries can reconstruct who held a fragment
                 * before it became an ingot. Witnessed by the closest
                 * signal-providing station; out-of-signal grabs are
                 * silently invisible (same fail-quiet semantics as
                 * EVT_ROCK_DESTROY). */
                emit_fragment_tow_event(w, a, sp);
            }
        }
    }
}

/* Slingshot release. Fire the towed rocks along the BAND AXIS using
 * the stored elastic energy of the stretched spring.
 *
 * Slingshot mental model:
 *   - The band points from rock -> ship. Releasing it accelerates the
 *     rock in that direction (toward the ship and past it).
 *   - Stored elastic PE = 0.5 * k * stretch² converts to KE
 *     (assuming unit rock mass): v_added = stretch * sqrt(K).
 *   - Plus a small floor (BASE_SPEED) so a tap with no stretch still
 *     throws something — tap-to-yeet, not tap-to-drop.
 *   - Plus the ship's velocity (you're moving with the rock when you
 *     release).
 *
 * Direction comes from band geometry, NOT ship.angle. Aim by
 * positioning yourself so the rock you want to throw is OPPOSITE the
 * target direction. That's the slingshot. The ship-facing angle was
 * cheesy because it broke the spatial intuition: you'd stretch east
 * and the rock would yet shoot wherever your nose was pointing.
 *
 * last_towed_token stays set for smelt provenance. thrown_by_token is the
 * short-lived combat owner used for damage and kill credit. */
static void release_towed_fragments(world_t *w, server_player_t *sp) {
    int16_t targets[10];
    int count = ship_towed_fragment_count(sp->ship);
    memcpy(targets, sp->ship->towed_fragments,
           (size_t)count * sizeof(targets[0]));
    for (int t = 0; t < count; t++) {
        int idx = targets[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        if (!w->asteroids[idx].active) continue;
        asteroid_t *a = &w->asteroids[idx];
        /* Chain-log the manual release. Same call covers innocent drops
         * (R-key tap) and the PvP fling (release at high stretch sends
         * the rock flying) — both are tow terminations from the chain
         * log's perspective. */
        emit_fragment_release_event(w, a, sp, FRAGMENT_RELEASE_MANUAL);
        ship_release_body_tow(sp->ship, a->pos, &a->vel);
        asteroid_mark_thrown(a, sp->session_token, ROCK_THROW_BALLISTIC_SECONDS);
        a->net_dirty = true;
        world_asteroid_clear_tractor(w, idx);
        /* last_towed_by / last_towed_token already set when the
         * tractor pulled the fragment in — leave them for smelt credit. */
    }
}

static void cancel_queued_tractor_holds(server_player_t *sp) {
    if (!sp) return;
    for (int i = 0; i < (int)sp->movement_queue_count; i++)
        sp->movement_queue[i].intent.tractor_hold = false;
}

static void apply_pod_band_force(server_player_t *sp, cargo_pod_t *pod, float dt) {
    vec2 source = ship_tow_hardpoint_world(sp->ship);
    int hardpoint = cargo_pod_tow_hardpoint(pod);
    if (hardpoint < 0) {
        hardpoint = cargo_pod_select_hardpoint(pod, source);
        cargo_pod_set_tow_hardpoint(pod, hardpoint);
    }
    ship_apply_cargo_pod_tow(sp->ship, pod, hardpoint, dt);
}

static bool ship_is_towing_pod(const ship_t *ship, int pod_idx) {
    if (!ship) return false;
    for (int i = 0; i < ship->towed_pod_count; i++)
        if (ship->towed_pods[i] == pod_idx) return true;
    return false;
}

static void step_towed_pod_forces(world_t *w, server_player_t *sp, float dt) {
    for (int t = 0; t < sp->ship->towed_pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS || !w->cargo_pods[idx].active)
            continue;
        cargo_pod_t *pod = &w->cargo_pods[idx];
        if (cargo_pod_player_tractor(pod) != player_slot_for_ptr(w, sp))
            continue;
        apply_pod_band_force(sp, pod, dt);

        resolve_towed_body_ship_overlap(sp->ship, &pod->pos, &pod->vel,
                                        pod->radius, 5.0f);
    }
}

static bool cargo_pod_module_tractor_player_collectible(const world_t *w,
                                                        const cargo_pod_t *pod);

static bool station_input_pickup_allowed(const world_t *w, const cargo_pod_t *pod,
                                         bool fresh_press) {
    int station = cargo_pod_custody_station(pod);
    if (station < 0) return true;
    int owner = -1, module = -1;
    if (cargo_pod_module_tractor_indices(pod, &owner, &module) &&
        owner == station && owner < MAX_STATIONS &&
        module >= 0 && module < MAX_MODULES_PER_STATION &&
        module < w->stations[owner].module_count &&
        w->stations[owner].modules[module].type == MODULE_DOCK)
        return true;
    return fresh_press;
}

static bool pod_sold_during_pickup(const world_t *w, const server_player_t *sp,
                                   int index) {
    return sp->sold_pod_generation[index] &&
           sp->sold_pod_generation[index] == w->cargo_pod_generation[index];
}

static void step_cargo_pod_collection(world_t *w, server_player_t *sp, float dt,
                                      bool fresh_press) {
    step_towed_pod_forces(w, sp, dt);

    if (!sp->ship->tractor_active || ship_tow_body_space(sp->ship) <= 0) return;

    float tr = ship_tractor_range(sp->ship);
    float tr_sq = tr * tr;
    commodity_t tow_filter = autopilot_tow_collection_filter(w, sp);
    int player_idx = player_slot_for_ptr(w, sp);
    for (int i = 0; i < MAX_CARGO_PODS && ship_tow_body_space(sp->ship) > 0; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        int tractor_player = cargo_pod_player_tractor(pod);
        if (tractor_player >= 0 && tractor_player != player_idx) continue;
        if (pod_sold_during_pickup(w, sp, i)) continue;
        int trade_owner = cargo_pod_station_trade_owner(w, pod);
        if (!cargo_pod_module_tractor_player_collectible(w, pod) &&
            (trade_owner < 0 || !station_input_pickup_allowed(w, pod, fresh_press))) {
            continue;
        }
        if (tow_filter != COMMODITY_COUNT && pod->commodity != tow_filter) continue;
        if (ship_is_towing_pod(sp->ship, i)) continue;
        if (v2_dist_sq(sp->ship->pos, pod->pos) > tr_sq) continue;
        if (trade_owner >= 0)
            cargo_pod_set_station_custody(pod, trade_owner);
        if (!player_attach_cargo_pod(w, sp, i)) continue;
        emit_event(w, (sim_event_t){.type = SIM_EVENT_PICKUP, .player_id = sp->id,
                                    .pickup = {.ore = (float)pod->quantity, .fragments = 1}});
    }
}

static void step_predicted_towed_body_forces(world_t *w, server_player_t *sp,
                                             float dt) {
    if (!w || !sp) return;

    bool separate_fragments = sp->input.tractor_hold;
    for (int t = 0; t < sp->ship->towed_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        asteroid_t *a = &w->asteroids[idx];
        if (!a->active || tow_overstretched(sp->ship, a->pos)) continue;
        apply_band_force(sp, a, dt);
        resolve_towed_body_ship_overlap(sp->ship, &a->pos, &a->vel,
                                        a->radius, 4.0f);
        if (separate_fragments)
            resolve_towed_fragment_neighbors(w, sp->ship, t, a);
    }

    for (int t = 0; t < sp->ship->towed_pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!pod->active || tow_overstretched(sp->ship, pod->pos)) continue;
        apply_pod_band_force(sp, pod, dt);
        resolve_towed_body_ship_overlap(sp->ship, &pod->pos, &pod->vel,
                                        pod->radius, 5.0f);
    }

    int sc_idx = sp->ship->towed_scaffold;
    if (sc_idx >= 0 && sc_idx < MAX_SCAFFOLDS) {
        scaffold_t *sc = &w->scaffolds[sc_idx];
        if (sc->active && sc->state == SCAFFOLD_TOWING)
            (void)apply_scaffold_tow_physics(sp, sc, dt);
    }
}

static void release_towed_pods(world_t *w, server_player_t *sp) {
    while (sp->ship->towed_pod_count > 0) {
        int idx = sp->ship->towed_pods[sp->ship->towed_pod_count - 1];
        if (idx >= 0 && idx < MAX_CARGO_PODS && w->cargo_pods[idx].active) {
            cargo_pod_t *pod = &w->cargo_pods[idx];
            ship_release_body_tow(sp->ship, pod->pos, &pod->vel);
            (void)player_detach_cargo_pod(w, sp, idx);
        } else {
            world_tow_links_refresh(w);
            break;
        }
    }
}

static bool station_hopper_matches_pod(const station_t *st,
                                       int module_idx,
                                       const cargo_pod_t *pod) {
    if (!st || !pod || module_idx < 0 ||
        module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    if (!pod->active || pod->shipment_id != 0 ||
        pod->commodity >= COMMODITY_COUNT) {
        return false;
    }
    if (!cargo_pod_has_exact_manifest(pod, pod->commodity)) return false;
    const station_module_t *hopper = &st->modules[module_idx];
    if (hopper->scaffold || hopper->type != MODULE_HOPPER) return false;
    return (commodity_t)hopper->commodity == pod->commodity;
}

static bool cargo_pod_manifest_origin_station(const cargo_pod_t *pod,
                                              int station_idx) {
    if (!pod || station_idx < 0 || station_idx >= MAX_STATIONS ||
        pod->manifest_count == 0 ||
        pod->manifest_count > CARGO_POD_MANIFEST_CAP) {
        return false;
    }
    for (uint16_t u = 0; u < pod->manifest_count; u++) {
        if (pod->manifest_units[u].origin_station != (uint8_t)station_idx)
            return false;
    }
    return true;
}

static bool cargo_pod_module_tractor_player_collectible(const world_t *w,
                                                        const cargo_pod_t *pod) {
    int station_idx = -1;
    int module_idx = -1;
    if (!cargo_pod_has_module_tractor(pod)) return true;
    if (!w || !cargo_pod_module_tractor_indices(pod, &station_idx,
                                                &module_idx)) {
        return false;
    }
    if (!cargo_pod_manifest_origin_station(pod, station_idx))
        return false;
    const station_t *st = &w->stations[station_idx];
    if (!station_is_active(st) || module_idx >= st->module_count)
        return false;
    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold || module->type == MODULE_DOCK)
        return false;
    return module_instance_output(module) == pod->commodity;
}

/* Feedback reads decoded pod summaries when the client has no manifest
 * rows. The authority's pickup predicate above keeps its full-row check. */
static bool tractor_feedback_module_output_collectible(const world_t *w,
                                                        const cargo_pod_t *pod) {
    if (!(pod->summary_flags & CARGO_POD_SUMMARY_EXACT_MATERIAL) ||
        !cargo_pod_has_module_tractor(pod))
        return cargo_pod_module_tractor_player_collectible(w, pod);
    int station_idx = -1, module_idx = -1;
    if (!w || !cargo_pod_module_tractor_indices(pod, &station_idx, &module_idx) ||
        pod->summary_origin_station != (uint8_t)(station_idx + 1))
        return false;
    const station_t *st = &w->stations[station_idx];
    if (!station_is_active(st) || module_idx >= st->module_count) return false;
    const station_module_t *module = &st->modules[module_idx];
    return !module->scaffold && module->type != MODULE_DOCK &&
        module_instance_output(module) == pod->commodity;
}

/* Keep feedback next to the pickup predicates. Prefer a usable target over
 * nearby scenery; show the nearest body within each reason. */
static void tractor_feedback_consider(tractor_feedback_t *out, int *best_rank,
                                      tractor_feedback_kind_t kind,
                                      entity_kind_t target_kind,
                                      float distance, float range) {
    int rank = kind == TRACTOR_FEEDBACK_READY ? 0 :
               kind == TRACTOR_FEEDBACK_FULL ? 1 :
               kind == TRACTOR_FEEDBACK_CLOSER ? 2 :
               (kind == TRACTOR_FEEDBACK_HELD || kind == TRACTOR_FEEDBACK_RESERVED) ? 3 : 4;
    if (rank > *best_rank ||
        (rank == *best_rank && distance >= out->distance)) return;
    *best_rank = rank;
    *out = (tractor_feedback_t){kind, target_kind, distance, range};
}

/* Clients may receive less identity evidence than the authority. Only report
 * a custody restriction supported by the local snapshot; READY still means
 * range, while the authoritative tow link confirms attachment. */
static bool tractor_feedback_cargo_reserved(const cargo_pod_t *pod,
                                             const server_player_t *sp) {
    if (pod->tow_owner_quarantine_record_id != 0 ||
        !actor_principal_is_canonical(&pod->tow_owner_principal)) return true;
    switch ((actor_principal_kind_t)pod->tow_owner_principal.kind) {
    case ACTOR_PRINCIPAL_NONE:
        return false;
    case ACTOR_PRINCIPAL_UNATTRIBUTED:
        return true; /* Live attachments were skipped by the caller. */
    case ACTOR_PRINCIPAL_PLAYER: {
        actor_principal_t player = actor_principal_none();
        return actor_principal_from_verified_player(sp, &player) &&
            !actor_principal_equal(&pod->tow_owner_principal, &player);
    }
    default:
        return true;
    }
}

tractor_feedback_t player_tractor_feedback(const world_t *w,
                                            const server_player_t *sp) {
    tractor_feedback_t out = {0};
    if (!w || !sp || !sp->ship || sp->docked) return out;
    int player_idx = player_slot_for_ptr(w, sp);
    if (player_idx < 0) return out;
    float range = ship_tractor_range(sp->ship);
    float nearby = fmaxf(range, FRAGMENT_NEARBY_RANGE);
    bool full = ship_tow_body_space(sp->ship) <= 0;
    commodity_t filter = autopilot_tow_collection_filter(w, sp);
    int best_rank = 5;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *a = &w->asteroids[i];
        if (!a->active || asteroid_tractor_player(a) == player_idx) continue;
        if (filter != COMMODITY_COUNT && a->commodity != filter) continue;
        float distance_sq = v2_dist_sq(sp->ship->pos, a->pos);
        if (distance_sq > nearby * nearby) continue;
        float distance = fixp_sqrtf(distance_sq);
        tractor_feedback_kind_t kind = a->tier != ASTEROID_TIER_S
            ? TRACTOR_FEEDBACK_MINE : asteroid_has_tractor(a)
            ? TRACTOR_FEEDBACK_HELD : distance > range
            ? TRACTOR_FEEDBACK_CLOSER : full
            ? TRACTOR_FEEDBACK_FULL : TRACTOR_FEEDBACK_READY;
        tractor_feedback_consider(&out, &best_rank, kind,
                                  ENTITY_KIND_ASTEROID, distance, range);
    }
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active || ship_is_towing_pod(sp->ship, i)) continue;
        if (filter != COMMODITY_COUNT && pod->commodity != filter) continue;
        float distance_sq = v2_dist_sq(sp->ship->pos, pod->pos);
        if (distance_sq > nearby * nearby) continue;
        float distance = fixp_sqrtf(distance_sq);
        int owner = cargo_pod_player_tractor(pod);
        bool held = (owner >= 0 && owner != player_idx) || pod_sold_during_pickup(w, sp, i) ||
            (!tractor_feedback_module_output_collectible(w, pod) &&
             (cargo_pod_station_trade_owner(w, pod) < 0 ||
              !station_input_pickup_allowed(w, pod, !sp->ship->tractor_active)));
        tractor_feedback_kind_t kind = held ? TRACTOR_FEEDBACK_HELD
            : tractor_feedback_cargo_reserved(pod, sp) ? TRACTOR_FEEDBACK_RESERVED
            : distance > range ? TRACTOR_FEEDBACK_CLOSER
            : full ? TRACTOR_FEEDBACK_FULL : TRACTOR_FEEDBACK_READY;
        tractor_feedback_consider(&out, &best_rank, kind,
                                  ENTITY_KIND_CARGO_POD, distance, range);
    }
    if (sp->ship->towed_scaffold < 0) {
        for (int i = 0; i < MAX_SCAFFOLDS; i++) {
            const scaffold_t *sc = &w->scaffolds[i];
            if (!sc->active || (sc->state != SCAFFOLD_LOOSE &&
                                sc->state != SCAFFOLD_TOWING)) continue;
            float distance_sq = v2_dist_sq(sp->ship->pos, sc->pos);
            if (distance_sq > nearby * nearby) continue;
            float distance = fixp_sqrtf(distance_sq);
            tractor_feedback_kind_t kind = sc->state != SCAFFOLD_LOOSE
                ? TRACTOR_FEEDBACK_HELD : distance > SCAFFOLD_PICKUP_RANGE
                ? TRACTOR_FEEDBACK_CLOSER : TRACTOR_FEEDBACK_READY;
            tractor_feedback_consider(&out, &best_rank, kind,
                                      ENTITY_KIND_SCAFFOLD, distance,
                                      SCAFFOLD_PICKUP_RANGE);
        }
    }
    return out;
}

static bool station_hopper_can_tractor_pod(const station_t *st,
                                           int module_idx,
                                           const cargo_pod_t *pod) {
    return pod && !cargo_pod_has_player_tractor(pod) &&
           station_hopper_matches_pod(st, module_idx, pod);
}

#define CARGO_POD_BREAK_SPEED 360.0f
#define CARGO_POD_BOUNCE_SCALE 1.65f

static vec2 station_module_cargo_mouth(const station_t *st,
                                       const station_module_t *module,
                                       const cargo_pod_t *pod) {
    if (!st || !module) return v2(0.0f, 0.0f);
    if (pod && module->type == MODULE_FURNACE && module->ring == 1 &&
        module->slot == 2 && station_has_refinery_cluster(st))
        return station_refinery_berth_position(st, pod->commodity == COMMODITY_FRAME
            ? REFINERY_FRAME_BERTH : REFINERY_OUTPUT_BERTH);
    vec2 module_pos = module_world_pos_ring(st, module->ring, module->slot);
    vec2 outward = v2_sub(module_pos, st->pos);
    float len = v2_len(outward);
    if (len > 0.001f) {
        outward = v2_scale(outward, 1.0f / len);
    } else {
        outward = v2_from_angle(module_angle_ring(st, module->ring,
                                                  module->slot));
    }
    float pod_radius = (pod && pod->radius > 0.0f) ? pod->radius : 18.0f;
    float holdout = STATION_MODULE_COL_RADIUS + pod_radius + 8.0f;
    return v2_add(module_pos, v2_scale(outward, holdout));
}

bool station_module_tractor_emitter(const world_t *w,
                                    int station_idx,
                                    int module_idx,
                                    vec2 target_pos,
                                    vec2 *out_emitter) {
    if (!w || !out_emitter || station_idx < 0 ||
        station_idx >= MAX_STATIONS || module_idx < 0 ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    return station_module_surface_point_toward(
        &w->stations[station_idx], module_idx, target_pos, out_emitter);
}

static bool sim_interaction_entity_live_position(
    const world_t *w,
    sim_interaction_entity_ref_t ref,
    vec2 fallback,
    vec2 *out_pos) {
    if (!w || !out_pos) return false;
    switch ((sim_interaction_entity_type_t)ref.type) {
    case SIM_INTERACTION_ENTITY_NONE:
        *out_pos = fallback;
        return true;
    case SIM_INTERACTION_ENTITY_CARGO_POD:
        if (ref.index < 0 || ref.index >= MAX_CARGO_PODS ||
            !w->cargo_pods[ref.index].active) {
            return false;
        }
        *out_pos = w->cargo_pods[ref.index].pos;
        return true;
    case SIM_INTERACTION_ENTITY_PLAYER_SHIP: {
        const ship_t *ship = world_player_ship_for_const(w, ref.index);
        if (!ship) return false;
        *out_pos = ship->pos;
        return true;
    }
    case SIM_INTERACTION_ENTITY_ASTEROID:
        if (ref.index < 0 || ref.index >= MAX_ASTEROIDS ||
            !w->asteroids[ref.index].active) {
            return false;
        }
        *out_pos = w->asteroids[ref.index].pos;
        return true;
    case SIM_INTERACTION_ENTITY_SCAFFOLD:
        if (ref.index < 0 || ref.index >= MAX_SCAFFOLDS ||
            !w->scaffolds[ref.index].active) {
            return false;
        }
        *out_pos = w->scaffolds[ref.index].pos;
        return true;
    case SIM_INTERACTION_ENTITY_STATION_MODULE:
        if (ref.index < 0 || ref.index >= MAX_STATIONS ||
            !station_exists(&w->stations[ref.index]) || ref.aux < 0 ||
            ref.aux >= w->stations[ref.index].module_count) {
            return false;
        }
        *out_pos = module_world_pos_ring(
            &w->stations[ref.index],
            w->stations[ref.index].modules[ref.aux].ring,
            w->stations[ref.index].modules[ref.aux].slot);
        return true;
    default:
        return false;
    }
}

bool sim_interaction_resolve_live_endpoints(
    const world_t *w,
    const sim_interaction_t *interaction,
    vec2 *out_source,
    vec2 *out_target) {
    if (!w || !interaction || !out_source || !out_target) return false;
    vec2 target = interaction->target_pos;
    if (!sim_interaction_entity_live_position(
            w, interaction->target, target, &target)) {
        return false;
    }

    vec2 source = interaction->source_pos;
    if (interaction->source.type ==
        SIM_INTERACTION_ENTITY_STATION_MODULE) {
        if (!station_module_tractor_emitter(
                w, interaction->source.index, interaction->source.aux,
                target, &source)) {
            return false;
        }
    } else if (!sim_interaction_entity_live_position(
                   w, interaction->source, source, &source)) {
        return false;
    }
    *out_source = source;
    *out_target = target;
    return true;
}

static int cargo_pod_module_hold_slot(const world_t *w,
                                      const cargo_pod_t *pod,
                                      int station_idx,
                                      int module_idx) {
    if (!w || !pod || station_idx < 0 || module_idx < 0)
        return 0;
    (void)station_idx;
    (void)module_idx;

    int self = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        if (&w->cargo_pods[i] == pod) {
            self = i;
            break;
        }
    }

    /* The old rank-among-active-pods layout retargeted every remaining pod
     * whenever an earlier pod was removed. A pod's world-pool identity is
     * stable for its lifetime, so use the complete pool index as a fixed,
     * collision-free parking identity. */
    return self;
}

static vec2 station_module_cargo_hold_anchor(const world_t *w,
                                             const station_t *st,
                                             int station_idx,
                                             int module_idx,
                                             const cargo_pod_t *pod,
                                             vec2 base_anchor,
                                             bool compact_lane) {
    if (!st || module_idx < 0 || module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return base_anchor;
    }

    const station_module_t *module = &st->modules[module_idx];
    vec2 module_pos = module_world_pos_ring(st, module->ring, module->slot);
    vec2 outward = v2_sub(module_pos, st->pos);
    float len = v2_len(outward);
    if (len > 0.001f) {
        outward = v2_scale(outward, 1.0f / len);
    } else {
        outward = v2_from_angle(module_angle_ring(st, module->ring,
                                                  module->slot));
    }
    if (compact_lane) {
        vec2 toward_lane = v2_sub(base_anchor, module_pos);
        float lane_len = v2_len(toward_lane);
        if (lane_len > 0.001f) {
            outward = v2_scale(toward_lane, 1.0f / lane_len);
        }
    }
    vec2 tangent = v2(-outward.y, outward.x);

    int slot = cargo_pod_module_hold_slot(w, pod, station_idx, module_idx);
    /* Eleven center-out lanes by six rows cover all 64 world-pool slots
     * without aliasing, while keeping the most distant anchor inside the
     * standard 300u hopper reach for normal pod radii. */
    static const int8_t lane_for_column[11] = {
         0, -1, 1, -2, 2, -3, 3, -4, 4, -5, 5,
    };
    int row = slot / 11;
    int lane = lane_for_column[slot % 11];

    float pod_radius = (pod && pod->radius > 0.0f) ? pod->radius : 18.0f;
    if (module->type == MODULE_FURNACE && pod && station_has_refinery_cluster(st) &&
        module->ring == 1 && module->slot == 2) {
        /* One live pod occupies each open rack. Overflow waits outside it. */
        vec2 rack = station_module_cargo_mouth(st, module, pod);
        bool first = true;
        for (int i = 0; i < slot; i++) {
            const cargo_pod_t *other = &w->cargo_pods[i];
            if (other->active && other->commodity == pod->commodity &&
                cargo_pod_is_tractored_by_module(other, station_idx, module_idx)) {
                first = false;
                break;
            }
        }
        if (first) return rack;
        vec2 axis = v2_from_angle(station_ring_rotation(st, 1));
        vec2 normal = v2(-axis.y, axis.x);
        float side = pod->commodity == COMMODITY_FRAME ? -1.0f : 1.0f;
        float spacing = 2.0f * pod_radius + 8.0f;
        return v2_add(rack, v2_add(v2_scale(axis, side * (slot % 8) * spacing),
                                   v2_scale(normal, -(1 + slot / 8) * spacing)));
    }
    if (module->type == MODULE_FURNACE && pod && pod->commodity == COMMODITY_FRAME) {
        int intake = station_furnace_hopper(st, module_idx);
        if (intake >= 0) {
            const station_module_t *hopper = &st->modules[intake];
            vec2 end = module_world_pos_ring(st, hopper->ring, hopper->slot);
            vec2 axis = v2_norm(v2_sub(end, module_pos));
            vec2 normal = v2(axis.y, -axis.x);
            float spacing = 2.0f * pod_radius + 8.0f;
            float along = lane_for_column[(slot / 2) % 8] * spacing;
            float across = (80.0f + (slot / 16) * spacing) * (slot % 2 ? -1.0f : 1.0f);
            return v2_add(module_pos, v2_add(v2_scale(axis, along), v2_scale(normal, across)));
        }
    }
    if (module->type == MODULE_HOPPER && pod && pod->commodity == COMMODITY_FERRITE_INGOT &&
        module->commodity == COMMODITY_FERRITE_INGOT && station_has_yard_berths(st)) {
        /* Fill the open radial lane before spreading toward the yard arms. */
        int ahead = 0;
        for (int i = 0; i < slot; i++) {
            const cargo_pod_t *other = &w->cargo_pods[i];
            if (other->active && other->commodity == pod->commodity &&
                cargo_pod_is_tractored_by_module(other, station_idx, module_idx)) ahead++;
        }
        row = ahead % 6;
        lane = lane_for_column[ahead / 6];
    }
    float lane_spacing = compact_lane ? pod_radius * 2.0f + 4.0f
                                      : pod_radius * 2.15f + 6.0f;
    float row_spacing = compact_lane ? pod_radius * 1.55f + 4.0f
                                     : pod_radius * 1.75f + 6.0f;
    vec2 spread = v2_add(v2_scale(tangent, (float)lane * lane_spacing),
                         v2_scale(outward, (float)row * row_spacing));
    return v2_add(base_anchor, spread);
}

static bool station_producer_can_tractor_output_pod(const station_t *st,
                                                    int module_idx,
                                                    const cargo_pod_t *pod) {
    if (!st || !pod || module_idx < 0 ||
        module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    if (pod->commodity >= COMMODITY_COUNT)
        return false;
    if (!cargo_pod_has_exact_manifest(pod, pod->commodity))
        return false;
    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold)
        return false;
    if (module->type == MODULE_FURNACE)
        return module_instance_output(module) == pod->commodity &&
               cargo_pod_custody_station(pod) == pod->manifest_units[0].origin_station;
    if (pod->manifest_count >= CARGO_POD_UNIT_CAPACITY)
        return false;
    const module_schema_t *schema = module_schema(module->type);
    if (!schema || schema->kind != MODULE_KIND_PRODUCER)
        return false;
    return module_instance_output(module) == pod->commodity;
}

static bool station_module_can_tractor_shell_frame_pod(const station_t *st,
                                                       int module_idx,
                                                       const cargo_pod_t *pod) {
    if (!st || !pod || module_idx < 0 ||
        module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    if (!cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME)) {
        return false;
    }
    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold) return false;
    if (module->type == MODULE_FURNACE) return true;
    const module_schema_t *schema = module_schema(module->type);
    return schema && schema->kind == MODULE_KIND_PRODUCER;
}

static bool station_shipyard_can_tractor_input_pod(
    const station_t *st, int module_idx, const cargo_pod_t *pod) {
    if (!st || !pod || pod->commodity >= COMMODITY_COUNT ||
        module_idx < 0 || module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION ||
        !cargo_pod_has_exact_manifest(pod, pod->commodity)) {
        return false;
    }
    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold || module->type != MODULE_SHIPYARD) return false;
    module_inputs_t required = module_required_inputs(MODULE_SHIPYARD);
    for (int i = 0; i < required.count; i++)
        if (required.commodities[i] == pod->commodity) return true;
    return false;
}

static float point_segment_dist_sq(vec2 p, vec2 a, vec2 b);

static bool station_module_input_hopper_for_pod(const station_t *st,
                                                int module_idx,
                                                const cargo_pod_t *pod,
                                                int *out_hopper,
                                                vec2 *out_anchor) {
    if (!st || !pod || pod->commodity >= COMMODITY_COUNT ||
        module_idx < 0 || module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    if (!cargo_pod_has_exact_manifest(pod, pod->commodity)) return false;

    const station_module_t *module = &st->modules[module_idx];
    if (module->scaffold || module->type == MODULE_FURNACE) return false;
    const module_schema_t *schema = module_schema(module->type);
    if (!schema || (schema->kind != MODULE_KIND_PRODUCER &&
                    schema->kind != MODULE_KIND_SHIPYARD)) {
        return false;
    }

    module_inputs_t req = module_instance_required_inputs(module);
    bool wants = false;
    for (int i = 0; i < req.count; i++) {
        if (req.commodities[i] == pod->commodity) {
            wants = true;
            break;
        }
    }
    if (!wants) return false;

    vec2 module_pos = module_world_pos_ring(st, module->ring, module->slot);
    int best_hopper = -1;
    vec2 best_hopper_pos = module_pos;
    float best_d = 1e18f;
    for (int h = 0; h < st->module_count && h < MAX_MODULES_PER_STATION; h++) {
        const station_module_t *hopper = &st->modules[h];
        if (hopper->scaffold || hopper->type != MODULE_HOPPER ||
            (commodity_t)hopper->commodity != pod->commodity) {
            continue;
        }
        vec2 hopper_pos = module_world_pos_ring(st, hopper->ring,
                                                hopper->slot);
        float d = v2_dist_sq(module_pos, hopper_pos);
        if (schema->kind == MODULE_KIND_SHIPYARD &&
            d > HOPPER_PULL_RANGE * HOPPER_PULL_RANGE) {
            continue;
        }
        if (best_hopper < 0 || d < best_d) {
            best_d = d;
            best_hopper = h;
            best_hopper_pos = hopper_pos;
        }
    }
    if (best_hopper < 0) return false;

    if (out_hopper) *out_hopper = best_hopper;
    if (out_anchor)
        *out_anchor = v2_scale(v2_add(module_pos, best_hopper_pos), 0.5f);
    return true;
}

static bool station_hopper_input_anchor_for_pod(const station_t *st,
                                                int hopper_idx,
                                                const cargo_pod_t *pod,
                                                int *out_consumer,
                                                vec2 *out_anchor) {
    if (!st || !pod || pod->commodity >= COMMODITY_COUNT ||
        hopper_idx < 0 || hopper_idx >= st->module_count ||
        hopper_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }
    const station_module_t *hopper = &st->modules[hopper_idx];
    if (hopper->scaffold || hopper->type != MODULE_HOPPER ||
        (commodity_t)hopper->commodity != pod->commodity) {
        return false;
    }

    vec2 hopper_pos = module_world_pos_ring(st, hopper->ring, hopper->slot);
    int best_consumer = -1;
    float best_d = HOPPER_PULL_RANGE * HOPPER_PULL_RANGE;
    vec2 best_anchor = hopper_pos;
    for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
        int matched_hopper = -1;
        vec2 anchor = hopper_pos;
        if (!station_module_input_hopper_for_pod(st, m, pod,
                                                 &matched_hopper,
                                                 &anchor) ||
            matched_hopper != hopper_idx) {
            continue;
        }
        const station_module_t *module = &st->modules[m];
        vec2 module_pos = module_world_pos_ring(st, module->ring, module->slot);
        float d = point_segment_dist_sq(pod->pos, module_pos, hopper_pos);
        if (d <= best_d) {
            best_d = d;
            best_consumer = m;
            best_anchor = anchor;
        }
    }

    if (best_consumer < 0) return false;
    if (out_consumer) *out_consumer = best_consumer;
    if (out_anchor) *out_anchor = best_anchor;
    return true;
}

static bool station_frame_hopper_shell_anchor_for_pod(const station_t *st,
                                                      int frame_hopper_idx,
                                                      const cargo_pod_t *pod,
                                                      int *out_furnace,
                                                      vec2 *out_anchor,
                                                      float *out_lane_dist_sq) {
    if (!st || !pod || !cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME) ||
        frame_hopper_idx < 0 || frame_hopper_idx >= st->module_count ||
        frame_hopper_idx >= MAX_MODULES_PER_STATION) {
        return false;
    }

    const station_module_t *frame_hopper = &st->modules[frame_hopper_idx];
    if (frame_hopper->scaffold || frame_hopper->type != MODULE_HOPPER ||
        (commodity_t)frame_hopper->commodity != COMMODITY_FRAME) {
        return false;
    }

    vec2 frame_hopper_pos = module_world_pos_ring(st, frame_hopper->ring,
                                                  frame_hopper->slot);
    float best_d = HOPPER_PULL_RANGE * HOPPER_PULL_RANGE;
    int best_furnace = -1;
    vec2 best_anchor = frame_hopper_pos;
    for (int f = 0; f < st->module_count && f < MAX_MODULES_PER_STATION; f++) {
        const station_module_t *furnace = &st->modules[f];
        if (furnace->scaffold || furnace->type != MODULE_FURNACE) continue;
        commodity_t ore = module_instance_input_ore(furnace);
        if (ore >= COMMODITY_RAW_ORE_COUNT) continue;

        vec2 furnace_pos = module_world_pos_ring(st, furnace->ring,
                                                 furnace->slot);
        int adj_rings[] = { furnace->ring + 1, furnace->ring - 1 };
        for (int ri = 0; ri < 2; ri++) {
            int adj = adj_rings[ri];
            if (adj < 1 || adj > STATION_NUM_RINGS) continue;
            for (int h = 0; h < st->module_count &&
                            h < MAX_MODULES_PER_STATION; h++) {
                const station_module_t *ore_hopper = &st->modules[h];
                if (ore_hopper->scaffold ||
                    ore_hopper->type != MODULE_HOPPER ||
                    ore_hopper->ring != adj ||
                    (commodity_t)ore_hopper->commodity != ore) {
                    continue;
                }
                vec2 ore_hopper_pos = module_world_pos_ring(
                    st, ore_hopper->ring, ore_hopper->slot);
                vec2 shell_anchor =
                    v2_scale(v2_add(furnace_pos, ore_hopper_pos), 0.5f);
                if (v2_dist_sq(frame_hopper_pos, shell_anchor) >
                    HOPPER_PULL_RANGE * HOPPER_PULL_RANGE) {
                    continue;
                }

                float d = point_segment_dist_sq(pod->pos, furnace_pos,
                                                ore_hopper_pos);
                if (d <= best_d) {
                    best_d = d;
                    best_furnace = f;
                    best_anchor = shell_anchor;
                }
            }
        }
    }

    if (best_furnace < 0) return false;
    if (out_furnace) *out_furnace = best_furnace;
    if (out_anchor) *out_anchor = best_anchor;
    if (out_lane_dist_sq) *out_lane_dist_sq = best_d;
    return true;
}

static float point_segment_dist_sq(vec2 p, vec2 a, vec2 b) {
    vec2 ab = v2_sub(b, a);
    float ab_sq = v2_len_sq(ab);
    if (ab_sq <= 0.0001f) return v2_dist_sq(p, a);
    float t = v2_dot(v2_sub(p, a), ab) / ab_sq;
    t = clampf(t, 0.0f, 1.0f);
    vec2 closest = v2_add(a, v2_scale(ab, t));
    return v2_dist_sq(p, closest);
}

static int cargo_pod_module_tractor_load(const world_t *w,
                                         int station_idx,
                                         int module_idx) {
    if (!w || station_idx < 0 || module_idx < 0) return 0;
    int load = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *other = &w->cargo_pods[i];
        int ps = -1;
        int pm = -1;
        if (!other->active ||
            !cargo_pod_module_tractor_indices(other, &ps, &pm) ||
            ps != station_idx || pm != module_idx) {
            continue;
        }
        load++;
    }
    return load;
}

static float cargo_pod_module_candidate_score(const world_t *w,
                                              int station_idx,
                                              int module_idx,
                                              float distance_sq,
                                              float acquire_sq) {
    /* Range is checked before scoring. Load chooses among reachable modules;
     * callers start at FLT_MAX so an occupied receiver remains eligible. */
    int load = cargo_pod_module_tractor_load(w, station_idx, module_idx);
    return distance_sq + (float)load * (acquire_sq +
                                        HOPPER_PULL_RANGE * HOPPER_PULL_RANGE);
}

static bool cargo_pod_find_furnace_shell_hopper(const world_t *w,
                                                const cargo_pod_t *pod,
                                                int *out_station,
                                                int *out_module) {
    if (!w || !cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME))
        return false;

    const float beam_intake_sq =
        HOPPER_INTAKE_STAGING_RANGE * HOPPER_INTAKE_STAGING_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_score = FLT_MAX;

    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;

        for (int fh = 0; fh < st->module_count &&
                         fh < MAX_MODULES_PER_STATION; fh++) {
            float lane_d = beam_intake_sq;
            if (!station_frame_hopper_shell_anchor_for_pod(st, fh, pod,
                                                           NULL, NULL,
                                                           &lane_d) ||
                lane_d > beam_intake_sq) {
                continue;
            }
            float score = cargo_pod_module_candidate_score(
                w, s, fh, lane_d, beam_intake_sq);
            if (score <= best_score) {
                best_score = score;
                best_station = s;
                best_module = fh;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_matching_hopper_module(const world_t *w,
                                                  const cargo_pod_t *pod,
                                                  bool demand_only,
                                                  int *out_station,
                                                  int *out_module) {
    if (!w || !pod || !cargo_pod_has_exact_manifest(pod, pod->commodity))
        return false;

    const float acquire_sq = HOPPER_PULL_RANGE * HOPPER_PULL_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_score = FLT_MAX;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            if (!station_hopper_matches_pod(st, m, pod)) continue;

            vec2 anchor = station_module_cargo_mouth(
                st, &st->modules[m], pod);
            if (demand_only &&
                !station_hopper_input_anchor_for_pod(st, m, pod,
                                                     NULL, NULL)) {
                continue;
            }
            float d = v2_dist_sq(pod->pos, anchor);
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(w, s, m, d,
                                                           acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_station = s;
                best_module = m;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_producer_output_module(const world_t *w,
                                                  const cargo_pod_t *pod,
                                                  int *out_station,
                                                  int *out_module) {
    if (!w || !pod || !cargo_pod_has_exact_manifest(pod, pod->commodity))
        return false;
    if (pod->manifest_count >= CARGO_POD_UNIT_CAPACITY)
        return false;

    const float acquire_sq = HOPPER_PULL_RANGE * HOPPER_PULL_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_score = FLT_MAX;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            if (!station_producer_can_tractor_output_pod(st, m, pod))
                continue;
            vec2 anchor = module_world_pos_ring(st, st->modules[m].ring,
                                                st->modules[m].slot);
            float d = v2_dist_sq(pod->pos, anchor);
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(w, s, m, d,
                                                           acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_station = s;
                best_module = m;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_module_input_module(const world_t *w,
                                               const cargo_pod_t *pod,
                                               int *out_station,
                                               int *out_module) {
    if (!w || !pod || !cargo_pod_has_exact_manifest(pod, pod->commodity))
        return false;

    const float acquire_sq = HOPPER_PULL_RANGE * HOPPER_PULL_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_score = FLT_MAX;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            int hopper_idx = -1;
            if (!station_module_input_hopper_for_pod(st, m, pod,
                                                     &hopper_idx, NULL))
                continue;
            const station_module_t *hopper = &st->modules[hopper_idx];
            const station_module_t *module = &st->modules[m];
            vec2 hopper_pos = station_module_cargo_mouth(
                st, hopper, pod);
            vec2 module_pos = station_module_cargo_mouth(
                st, module, pod);
            float hopper_d = v2_dist_sq(pod->pos, hopper_pos);
            float module_d = v2_dist_sq(pod->pos, module_pos);
            int owner_module = hopper_d <= module_d
                ? hopper_idx : m;
            float d = hopper_d <= module_d
                ? hopper_d : module_d;
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(
                w, s, owner_module, d, acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_station = s;
                best_module = owner_module;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_shell_frame_module(const world_t *w,
                                              const cargo_pod_t *pod,
                                              int *out_station,
                                              int *out_module) {
    if (!w || !cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME))
        return false;

    const float acquire_sq =
        HOPPER_INTAKE_STAGING_RANGE * HOPPER_INTAKE_STAGING_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_score = FLT_MAX;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            if (!station_module_can_tractor_shell_frame_pod(st, m, pod))
                continue;
            vec2 anchor = module_world_pos_ring(st, st->modules[m].ring,
                                                st->modules[m].slot);
            float d = v2_dist_sq(pod->pos, anchor);
            if (st->modules[m].type == MODULE_FURNACE &&
                station_has_refinery_cluster(st))
                d = fminf(d, v2_dist_sq(pod->pos,
                    station_module_cargo_mouth(st, &st->modules[m], pod)));
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(w, s, m, d,
                                                           acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_station = s;
                best_module = m;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_station_work_module(const world_t *w,
                                               int station_idx,
                                               const cargo_pod_t *pod,
                                               int *out_module) {
    if (!w || !pod || station_idx < 0 || station_idx >= MAX_STATIONS ||
        !cargo_pod_has_exact_manifest(pod, pod->commodity)) {
        return false;
    }

    const station_t *st = &w->stations[station_idx];
    if (!station_is_active(st)) return false;

    const float acquire_sq =
        HOPPER_INTAKE_STAGING_RANGE * HOPPER_INTAKE_STAGING_RANGE;
    int best_module = -1;
    float best_score = FLT_MAX;
    bool frame_pod = cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME);

    if (frame_pod) {
        for (int fh = 0; fh < st->module_count &&
                         fh < MAX_MODULES_PER_STATION; fh++) {
            float lane_d = acquire_sq;
            if (!station_frame_hopper_shell_anchor_for_pod(st, fh, pod,
                                                           NULL, NULL,
                                                           &lane_d) ||
                lane_d > acquire_sq) {
                continue;
            }
            float score = cargo_pod_module_candidate_score(
                w, station_idx, fh, lane_d, acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_module = fh;
            }
        }
        if (best_module >= 0) {
            if (out_module) *out_module = best_module;
            return true;
        }

        best_score = FLT_MAX;
        for (int m = 0; m < st->module_count &&
                        m < MAX_MODULES_PER_STATION; m++) {
            vec2 anchor;
            if (!station_hopper_matches_pod(st, m, pod)) continue;
            anchor = module_world_pos_ring(st, st->modules[m].ring,
                                           st->modules[m].slot);
            if (!station_hopper_input_anchor_for_pod(st, m, pod,
                                                     NULL, &anchor)) {
                continue;
            }
            float d = v2_dist_sq(pod->pos, anchor);
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(
                w, station_idx, m, d, acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_module = m;
            }
        }
        if (best_module >= 0) {
            if (out_module) *out_module = best_module;
            return true;
        }
    }

    best_score = FLT_MAX;
    for (int m = 0; m < st->module_count &&
                    m < MAX_MODULES_PER_STATION; m++) {
        if (!station_hopper_matches_pod(st, m, pod)) continue;
        vec2 anchor = module_world_pos_ring(st, st->modules[m].ring,
                                            st->modules[m].slot);
        float d = v2_dist_sq(pod->pos, anchor);
        if (d > acquire_sq) continue;
        float score = cargo_pod_module_candidate_score(
            w, station_idx, m, d, acquire_sq);
        if (score <= best_score) {
            best_score = score;
            best_module = m;
        }
    }
    if (best_module >= 0) {
        if (out_module) *out_module = best_module;
        return true;
    }

    best_score = FLT_MAX;
    for (int m = 0; m < st->module_count &&
                    m < MAX_MODULES_PER_STATION; m++) {
        int hopper_idx = -1;
        if (!station_module_input_hopper_for_pod(st, m, pod,
                                                 &hopper_idx, NULL)) {
            continue;
        }
        const station_module_t *module = &st->modules[m];
        const station_module_t *hopper = &st->modules[hopper_idx];
        vec2 module_pos = module_world_pos_ring(st, module->ring,
                                                module->slot);
        vec2 hopper_pos = module_world_pos_ring(st, hopper->ring,
                                                hopper->slot);
        float d = point_segment_dist_sq(pod->pos, module_pos, hopper_pos);
        if (d > acquire_sq) continue;
        float score = cargo_pod_module_candidate_score(
            w, station_idx, m, d, acquire_sq);
        if (score <= best_score) {
            best_score = score;
            best_module = m;
        }
    }
    if (best_module >= 0) {
        if (out_module) *out_module = best_module;
        return true;
    }

    best_score = FLT_MAX;
    for (int m = 0; m < st->module_count &&
                    m < MAX_MODULES_PER_STATION; m++) {
        if (!station_producer_can_tractor_output_pod(st, m, pod))
            continue;
        vec2 anchor = module_world_pos_ring(st, st->modules[m].ring,
                                            st->modules[m].slot);
        float d = v2_dist_sq(pod->pos, anchor);
        if (d > acquire_sq) continue;
        float score = cargo_pod_module_candidate_score(
            w, station_idx, m, d, acquire_sq);
        if (score <= best_score) {
            best_score = score;
            best_module = m;
        }
    }
    if (best_module >= 0) {
        if (out_module) *out_module = best_module;
        return true;
    }

    if (frame_pod) {
        best_score = FLT_MAX;
        for (int m = 0; m < st->module_count &&
                        m < MAX_MODULES_PER_STATION; m++) {
            if (!station_module_can_tractor_shell_frame_pod(st, m, pod))
                continue;
            vec2 anchor = module_world_pos_ring(st, st->modules[m].ring,
                                                st->modules[m].slot);
            float d = v2_dist_sq(pod->pos, anchor);
            if (st->modules[m].type == MODULE_FURNACE &&
                station_has_refinery_cluster(st))
                d = fminf(d, v2_dist_sq(pod->pos,
                    station_module_cargo_mouth(st, &st->modules[m], pod)));
            if (d > acquire_sq) continue;
            float score = cargo_pod_module_candidate_score(
                w, station_idx, m, d, acquire_sq);
            if (score <= best_score) {
                best_score = score;
                best_module = m;
            }
        }
    }

    if (best_module < 0) return false;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_station_dock_module(const world_t *w,
                                               const cargo_pod_t *pod,
                                               int *out_station,
                                               int *out_module) {
    if (!w || !pod || pod->shipment_id != 0 ||
        !cargo_pod_has_exact_manifest(pod, pod->commodity)) {
        return false;
    }
    const float catch_speed = CARGO_POD_BREAK_SPEED * 0.85f;
    if (v2_len_sq(pod->vel) > catch_speed * catch_speed)
        return false;

    const float acquire_sq =
        CARGO_POD_DOCK_TRACTOR_RANGE * CARGO_POD_DOCK_TRACTOR_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_d = acquire_sq;
    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        int custody_station = cargo_pod_custody_station(pod);
        bool station_origin = custody_station == s;
        if (!station_origin) {
            station_origin = pod->manifest_count > 0;
            for (uint16_t u = 0; u < pod->manifest_count && station_origin; u++) {
                if (pod->manifest_units[u].origin_station != (uint8_t)s)
                    station_origin = false;
            }
        }
        if (!station_origin) continue;
        bool hopper_claim_nearby = false;
        for (int h = 0; h < st->module_count && h < MAX_MODULES_PER_STATION; h++) {
            if (!station_hopper_matches_pod(st, h, pod)) continue;
            vec2 hopper_pos = module_world_pos_ring(st, st->modules[h].ring,
                                                    st->modules[h].slot);
            if (v2_dist_sq(pod->pos, hopper_pos) <=
                HOPPER_PULL_RANGE * HOPPER_PULL_RANGE) {
                hopper_claim_nearby = true;
                break;
            }
        }
        if (hopper_claim_nearby) continue;
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            if (!station_dock_can_tractor_trade_pod(st, m, pod)) continue;
            vec2 anchor = station_module_cargo_mouth(st, &st->modules[m], pod);
            float d = v2_dist_sq(pod->pos, anchor);
            if (d <= best_d) {
                best_d = d;
                best_station = s;
                best_module = m;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_find_black_market_dock_module(world_t *w,
                                                    const cargo_pod_t *pod,
                                                    int *out_station,
                                                    int *out_module) {
    if (!w || !pod || pod->shipment_id != 0 ||
        !cargo_pod_has_exact_manifest(pod, pod->commodity)) {
        return false;
    }
    const float acquire_sq =
        CARGO_POD_DOCK_TRACTOR_RANGE * CARGO_POD_DOCK_TRACTOR_RANGE;
    int best_station = -1;
    int best_module = -1;
    float best_d = acquire_sq;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if ((!station_exists(st) || st->scaffold || st->planned) ||
            !station_policy_accepts_contract_bound_cargo(st) ||
            black_market_pod_quote(st, pod) <= FLOAT_EPSILON) {
            continue;
        }
        for (int m = 0; m < st->module_count && m < MAX_MODULES_PER_STATION; m++) {
            const station_module_t *module = &st->modules[m];
            if (module->scaffold || module->type != MODULE_DOCK) continue;
            vec2 anchor = station_module_cargo_mouth(st, module, pod);
            float d = v2_dist_sq(pod->pos, anchor);
            if (d <= best_d) {
                best_d = d;
                best_station = s;
                best_module = m;
            }
        }
    }

    if (best_station < 0 || best_module < 0) return false;
    if (out_station) *out_station = best_station;
    if (out_module) *out_module = best_module;
    return true;
}

typedef struct {
    int station_idx;
    int module_idx;
    int work_module;
    vec2 anchor;
    vec2 anchor_vel;
    tractor_beam_t beam;
} cargo_pod_module_tractor_link_t;

static bool cargo_pod_current_module_tractor_link(
    const world_t *w,
    const cargo_pod_t *pod,
    cargo_pod_module_tractor_link_t *out_link) {
    int station_idx = -1;
    int module_idx = -1;
    if (!w || !pod ||
        !cargo_pod_module_tractor_indices(pod, &station_idx, &module_idx)) {
        return false;
    }
    if (station_idx < 0 || station_idx >= MAX_STATIONS) return false;
    const station_t *st = &w->stations[station_idx];
    bool dock_owner = station_dock_can_tractor_trade_pod(st, module_idx, pod);
    bool valid_owner = station_hopper_can_tractor_pod(st, module_idx, pod) ||
                       dock_owner ||
                       station_module_input_hopper_for_pod(st, module_idx, pod,
                                                           NULL, NULL) ||
                       station_shipyard_can_tractor_input_pod(
                           st, module_idx, pod) ||
                       station_producer_can_tractor_output_pod(st, module_idx, pod) ||
                       station_module_can_tractor_shell_frame_pod(st, module_idx, pod);
    bool station_can_hold = station_is_active(st) ||
        (dock_owner && station_provides_docking(st) &&
         station_policy_accepts_contract_bound_cargo(st));
    if (!station_can_hold || !valid_owner) return false;

    const station_module_t *held_module = &st->modules[module_idx];
    vec2 mouth = station_module_cargo_mouth(st, held_module, pod);
    vec2 anchor = mouth;
    if (held_module->type == MODULE_HOPPER && pod->commodity == COMMODITY_FRAME) {
        vec2 center = module_world_pos_ring(st, held_module->ring, held_module->slot);
        vec2 radial = v2_sub(center, st->pos);
        if (station_has_yard_berths(st)) {
            /* Either lip can receive frames without crossing the arm. */
            for (int i = 0; i < st->module_count; i++) {
                const station_module_t *press = &st->modules[i];
                if (press->type != MODULE_FRAME_PRESS ||
                    !station_modules_adjacent(st, i, module_idx)) continue;
                vec2 lip = station_module_cargo_mouth(st, press, pod);
                if (v2_dist_sq(lip, pod->pos) < v2_dist_sq(mouth, pod->pos)) anchor = lip;
                break;
            }
        } else if (v2_dot(v2_sub(pod->pos, center), radial) < 0.0f &&
            v2_dist_sq(pod->pos, st->pos) < v2_len_sq(radial))
            anchor = v2_sub(center, v2_sub(mouth, center));
    }
    int work_module = module_idx;
    bool compact_lane = false;
    if (station_module_input_hopper_for_pod(st, module_idx, pod,
                                            NULL, NULL)) {
        work_module = module_idx;
        compact_lane = true;
    } else {
        int consumer_idx = -1;
        if (station_hopper_input_anchor_for_pod(st, module_idx, pod,
                                                &consumer_idx,
                                                NULL)) {
            work_module = consumer_idx;
            compact_lane = true;
        } else {
            int furnace_idx = -1;
            if (station_frame_hopper_shell_anchor_for_pod(st, module_idx, pod,
                                                          &furnace_idx,
                                                          NULL,
                                                          NULL)) {
                work_module = furnace_idx;
                compact_lane = true;
            }
        }
    }
    anchor = station_module_cargo_hold_anchor(w, st, station_idx, module_idx,
                                              pod, anchor, compact_lane);
    float valid_range =
        cargo_pod_module_tractor_range_for_pod(held_module->type, pod);
    tractor_beam_t reach = cargo_pod_module_tractor_beam(valid_range);
    if (!tractor_beam_points_in_range(mouth, pod->pos, &reach))
        return false;

    /* The module mouth owns the real acquisition range. The resolved hold
     * point can be offset to give multiple pods stable parking slots, so its
     * spring range includes that offset without granting any extra mouth-
     * relative acquisition reach. */
    tractor_beam_t pod_tractor =
        cargo_pod_module_tractor_beam(
            valid_range + v2_len(v2_sub(anchor, mouth)));

    if (out_link) {
        *out_link = (cargo_pod_module_tractor_link_t){
            .station_idx = station_idx,
            .module_idx = module_idx,
            .work_module = work_module,
            .anchor = anchor,
            .anchor_vel = station_ring_point_velocity(
                st, held_module->ring, anchor),
            .beam = pod_tractor,
        };
    }
    return true;
}

static bool cargo_pod_at_tractor_anchor(
    const cargo_pod_t *pod, const cargo_pod_module_tractor_link_t *link) {
    const float capture_radius = 48.0f;
    const float capture_speed = 60.0f;
    if (v2_dist_sq(pod->pos, link->anchor) >
        capture_radius * capture_radius) {
        return false;
    }
    vec2 relative_vel = v2_sub(pod->vel, link->anchor_vel);
    return v2_len_sq(relative_vel) <= capture_speed * capture_speed;
}

bool cargo_pod_module_tractor_arrived(const world_t *w,
                                      const cargo_pod_t *pod,
                                      int station_idx,
                                      int module_idx) {
    cargo_pod_module_tractor_link_t link;
    if (!cargo_pod_current_module_tractor_link(w, pod, &link) ||
        link.station_idx != station_idx || link.module_idx != module_idx) {
        return false;
    }
    return cargo_pod_at_tractor_anchor(pod, &link);
}

bool cargo_pod_module_tractor_anchor(const world_t *w,
                                     const cargo_pod_t *pod,
                                     int station_idx,
                                     int module_idx,
                                     vec2 *out_anchor) {
    cargo_pod_module_tractor_link_t link;
    if (!out_anchor ||
        !cargo_pod_current_module_tractor_link(w, pod, &link) ||
        link.station_idx != station_idx || link.module_idx != module_idx) {
        return false;
    }
    *out_anchor = link.anchor;
    return true;
}

static bool cargo_pod_try_acquire_module_tractor(world_t *w, int pod_idx,
                                                 cargo_pod_t *pod) {
    if (!w || !pod || !pod->active || cargo_pod_has_player_tractor(pod) ||
        cargo_pod_has_module_tractor(pod)) {
        return false;
    }
    if (!cargo_pod_has_exact_manifest(pod, pod->commodity)) return false;

    int best_station = -1;
    int best_module = -1;
    bool local_output_handoff = false;
    int output_station = -1;
    int output_module = -1;
    if (cargo_pod_find_producer_output_module(w, pod,
                                              &output_station,
                                              &output_module) &&
        cargo_pod_manifest_origin_station(pod, output_station)) {
        best_station = output_station;
        best_module = output_module;
        local_output_handoff = true;
    }
    bool frame_pod = cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME);
    if (!local_output_handoff && frame_pod) {
        if (!cargo_pod_find_furnace_shell_hopper(w, pod,
                                                 &best_station,
                                                 &best_module)) {
            (void)cargo_pod_find_matching_hopper_module(w, pod, true,
                                                        &best_station,
                                                        &best_module);
        }
    }
    if (best_station < 0 || best_module < 0) {
        (void)cargo_pod_find_matching_hopper_module(w, pod, false,
                                                    &best_station,
                                                    &best_module);
    }
    if (best_station < 0 || best_module < 0) {
        if (!cargo_pod_find_module_input_module(w, pod,
                                                &best_station,
                                                &best_module)) {
            if (!cargo_pod_find_furnace_shell_hopper(w, pod,
                                                     &best_station,
                                                     &best_module)) {
                if (!cargo_pod_find_producer_output_module(w, pod,
                                                           &best_station,
                                                           &best_module)) {
                    if (!cargo_pod_find_shell_frame_module(w, pod,
                                                           &best_station,
                                                           &best_module)) {
                        if (!cargo_pod_find_station_dock_module(w, pod,
                                                                &best_station,
                                                                &best_module)) {
                            return false;
                        }
                    }
                }
            }
        }
    }
    return world_cargo_pod_set_module_tractor(
        w, pod_idx, best_station, best_module);
}

static bool station_player_buy_intent_targets_pod(const world_t *w,
                                                  int station_idx,
                                                  int pod_idx,
                                                  const cargo_pod_t *pod) {
    if (!w || !pod || station_idx < 0 || station_idx >= MAX_STATIONS ||
        pod_idx < 0 || pod_idx >= MAX_CARGO_PODS ||
        pod->commodity >= COMMODITY_COUNT) {
        return false;
    }

    for (int p = 0; p < MAX_PLAYERS; p++) {
        const server_player_t *sp = &w->players[p];
        if (!server_player_is_gameplay_ready(sp) ||
            !sp->input.buy_product ||
            sp->input.buy_commodity != pod->commodity) {
            continue;
        }
        bool buying_here =
            (sp->docked && sp->current_station == station_idx) ||
            (!sp->docked && sp->in_dock_range &&
             sp->nearby_station == station_idx);
        if (!buying_here) continue;
        if (!sp->input.buy_station_pod ||
            sp->input.buy_station_pod_index == (uint16_t)pod_idx) {
            return true;
        }
    }
    return false;
}

static bool station_has_routed_recipe_input(
    const world_t *w, int station_idx, commodity_t commodity,
    const cargo_pod_t *exclude) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        commodity >= COMMODITY_COUNT) {
        return false;
    }
    const station_t *st = &w->stations[station_idx];
    if (station_stored_inventory_amount(st, commodity) >= 1.0f)
        return true;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *candidate = &w->cargo_pods[i];
        int owner_station = -1;
        int owner_module = -1;
        if (candidate == exclude ||
            !cargo_pod_has_exact_manifest(candidate, commodity) ||
            !cargo_pod_module_tractor_indices(
                candidate, &owner_station, &owner_module) ||
            owner_station != station_idx) {
            continue;
        }
        return true;
    }
    return false;
}

static bool cargo_pod_find_ready_producer_input(
    const world_t *w, int station_idx, const cargo_pod_t *pod,
    int *out_module) {
    if (!w || !pod || station_idx < 0 || station_idx >= MAX_STATIONS ||
        pod->commodity >= COMMODITY_COUNT) {
        return false;
    }
    const station_t *st = &w->stations[station_idx];
    int best_module = -1;
    int best_score = -1;
    for (int m = 0; m < st->module_count &&
                    m < MAX_MODULES_PER_STATION; m++) {
        const station_module_t *module = &st->modules[m];
        producer_recipe_t recipe = {0};
        if (module->scaffold || module->type == MODULE_FURNACE ||
            !producer_recipe_for_module(module->type, &recipe) ||
            recipe.input_count <= 1) {
            continue;
        }
        bool wants_pod = false;
        bool other_inputs_ready = true;
        int ready_others = 0;
        for (size_t input = 0; input < recipe.input_count; input++) {
            if (recipe.inputs[input] == pod->commodity && !wants_pod) {
                wants_pod = true;
                continue;
            }
            if (!station_has_routed_recipe_input(
                    w, station_idx, recipe.inputs[input], pod)) {
                other_inputs_ready = false;
                break;
            }
            ready_others++;
        }
        if (!wants_pod || !other_inputs_ready) continue;
        /* Keep a complete multi-input batch together. A frame + cuprite +
         * crystal set therefore routes to Engine Fab before a two-input fab
         * can steal one member and strand the rest. */
        int score = ready_others * 100 + (int)recipe.input_count;
        if (score > best_score) {
            best_score = score;
            best_module = m;
        }
    }
    if (best_module < 0) return false;
    if (out_module) *out_module = best_module;
    return true;
}

static bool cargo_pod_try_handoff_from_station_module(world_t *w,
                                                      int pod_idx,
                                                      cargo_pod_t *pod) {
    int station_idx = -1;
    int module_idx = -1;
    int best_module = -1;
    if (!w || !pod || !pod->active || pod_idx < 0 ||
        pod_idx >= MAX_CARGO_PODS || cargo_pod_has_player_tractor(pod) ||
        !cargo_pod_module_tractor_indices(pod, &station_idx, &module_idx)) {
        return false;
    }
    if (station_idx < 0 || station_idx >= MAX_STATIONS) return false;
    station_t *st = &w->stations[station_idx];
    if (module_idx < 0 || module_idx >= st->module_count ||
        module_idx >= MAX_MODULES_PER_STATION) return false;
    const station_module_t *module = &st->modules[module_idx];
    if (module->type == MODULE_SHIPYARD && pod->commodity == COMMODITY_FRAME) {
        for (int h = 0; h < st->module_count && h < MAX_MODULES_PER_STATION; h++) {
            const station_module_t *hopper = &st->modules[h];
            if (hopper->ring <= module->ring || hopper->ring > STATION_NUM_RINGS ||
                !station_hopper_can_tractor_pod(st, h, pod)) continue;
            vec2 center = module_world_pos_ring(st, hopper->ring, hopper->slot);
            if (v2_dot(v2_sub(pod->pos, center), v2_sub(center, st->pos)) < 0.0f)
                continue;
            vec2 mouth = station_module_cargo_mouth(st, hopper, pod);
            if (v2_dist_sq(pod->pos, mouth) <= HOPPER_PULL_RANGE * HOPPER_PULL_RANGE)
                return world_cargo_pod_set_module_tractor(w, pod_idx, station_idx, h);
        }
    }
    bool dock_owner = station_dock_can_tractor_trade_pod(
        st, module_idx, pod);
    bool producer_owner = station_producer_can_tractor_output_pod(
        st, module_idx, pod);
    bool hopper_owner = station_hopper_can_tractor_pod(
        st, module_idx, pod);
    if (!dock_owner && !producer_owner && !hopper_owner)
        return false;
    if (dock_owner &&
        station_player_buy_intent_targets_pod(w, station_idx, pod_idx, pod))
        return false;
    if (hopper_owner &&
        cargo_pod_custody_station(pod) == station_idx &&
        pod->age < CARGO_POD_SECURITY_HOLD_SECONDS) {
        return false;
    }
    if (!cargo_pod_module_tractor_arrived(w, pod, station_idx, module_idx))
        return false;
    /* Prospect's output rack shares one edge with the dock. Stage a
     * cooled surplus load there for sale while keeping the other bars. */
    if (producer_owner && module->type == MODULE_FURNACE && station_has_refinery_cluster(st) &&
        pod->commodity == COMMODITY_FERRITE_INGOT && !cargo_pod_hot_billet(pod, w->time) &&
        cargo_pod_custody_station(pod) == station_idx && !pod->shipment_id) {
        bool spare = false;
        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            const cargo_pod_t *other = &w->cargo_pods[i];
            if (!other->active || i == pod_idx || other->commodity != pod->commodity) continue;
            if (cargo_pod_is_station_market_pod(w, other, station_idx)) return false;
            if (cargo_pod_is_tractored_by_module(other, station_idx, module_idx)) spare = true;
        }
        if (spare)
            for (int d = 0; d < st->module_count; d++)
                if (station_dock_can_tractor_trade_pod(st, d, pod) && st->modules[d].ring == 1)
                    return world_cargo_pod_set_module_tractor(w, pod_idx, station_idx, d);
        return false;
    }
    if (hopper_owner) {
        if (!cargo_pod_find_ready_producer_input(
                w, station_idx, pod, &best_module)) return false;
    } else if (!cargo_pod_find_station_work_module(
                   w, station_idx, pod, &best_module)) return false;
    if (best_module < 0 || best_module == module_idx ||
        best_module >= st->module_count ||
        best_module >= MAX_MODULES_PER_STATION) {
        return false;
    }

    if (!dock_owner && !station_modules_adjacent(st, module_idx, best_module))
        return false;
    if (!world_cargo_pod_set_module_tractor(
            w, pod_idx, station_idx, best_module)) return false;
    st->modules[module_idx].active_pulse = 1.0f;
    st->modules[best_module].active_pulse = 1.0f;
    return true;
}

static bool cargo_pod_try_handoff_to_matching_hopper(world_t *w,
                                                     int pod_idx,
                                                     cargo_pod_t *pod) {
    int tractor_player = cargo_pod_player_tractor(pod);
    if (!w || !pod || !pod->active || pod_idx < 0 ||
        pod_idx >= MAX_CARGO_PODS || tractor_player < 0 ||
        tractor_player >= MAX_PLAYERS) {
        return false;
    }

    int best_station = -1;
    int best_module = -1;
    int output_station = -1;
    int output_module = -1;
    if (cargo_pod_find_producer_output_module(w, pod,
                                              &output_station,
                                              &output_module) &&
        cargo_pod_manifest_origin_station(pod, output_station)) {
        /* A press and its new adjacent frame rack share a pull radius.
         * Only a deliberate delivery touching the rack overrides pickup. */
        const station_t *source = &w->stations[output_station];
        for (int i = 0; i < source->module_count; i++) {
            if (!station_hopper_matches_pod(source, i, pod) ||
                !station_modules_adjacent(source, output_module, i)) continue;
            const station_module_t *rack = &source->modules[i];
            vec2 center = module_world_pos_ring(source, rack->ring, rack->slot);
            float reach = STATION_MODULE_COL_RADIUS + pod->radius;
            if (v2_dist_sq(pod->pos, center) > reach * reach) continue;
            best_station = output_station;
            best_module = i;
            break;
        }
        if (best_module < 0) return false;
    }
    bool frame_pod = cargo_pod_has_exact_manifest(pod, COMMODITY_FRAME);
    if (best_module < 0 && frame_pod) {
        if (!cargo_pod_find_furnace_shell_hopper(w, pod,
                                                 &best_station,
                                                 &best_module)) {
            (void)cargo_pod_find_matching_hopper_module(w, pod, true,
                                                        &best_station,
                                                        &best_module);
        }
    }
    if (best_station < 0 || best_module < 0) {
        (void)cargo_pod_find_matching_hopper_module(w, pod, false,
                                                    &best_station,
                                                    &best_module);
    }
    if (best_station < 0 || best_module < 0) {
        if (!cargo_pod_find_module_input_module(w, pod,
                                                &best_station,
                                                &best_module)) {
            if (!cargo_pod_find_furnace_shell_hopper(w, pod,
                                                     &best_station,
                                                     &best_module)) {
                if (!cargo_pod_find_producer_output_module(w, pod,
                                                           &best_station,
                                                           &best_module)) {
                    if (!cargo_pod_find_shell_frame_module(w, pod,
                                                           &best_station,
                                                           &best_module)) {
                        if (!cargo_pod_find_black_market_dock_module(
                                w, pod, &best_station, &best_module)) {
                            return false;
                        }
                    }
                }
            }
        }
    }

    server_player_t *sp = &w->players[tractor_player];
    station_t *st = &w->stations[best_station];
    int owner_station = cargo_pod_custody_station(pod);
    /* Dock alignment can put a purchased frame tow inside the yard's intake. */
    if (sp->docked && sp->current_station == best_station && frame_pod &&
        station_has_yard_berths(st) && cargo_pod_manifest_origin_station(pod, best_station))
        return false;
    /* The player keeps a picked-up source crate until an explicit release.
     * This lets its tow clear the producer or source hopper. Release puts the
     * loose crate back through normal station acquisition. */
    if (owner_station == best_station &&
        station_owned_pod_inside_charge_boundary(w, owner_station, pod)) {
        return false;
    }
    if (owner_station >= 0) {
        (void)charge_station_owned_pod_if_due(w, pod_idx, pod);
        if (cargo_pod_custody_station(pod) >= 0)
            return false;
    }
    station_intake_sale_t sale = {0};
    if (!station_intake_stage_pod_sale(
            w, sp, st, best_station, pod, &sale)) {
        return false;
    }

    if (!player_detach_cargo_pod(w, sp, pod_idx)) return false;
    if (!world_cargo_pod_set_module_tractor(
            w, pod_idx, best_station, best_module)) {
        /* Restore the physical owner when the station relation cannot be
         * published. No ledger or contract mutation has happened yet. */
        (void)world_cargo_pod_set_player_tractor(
            w, pod_idx, tractor_player);
        return false;
    }
    if (!station_intake_commit_pod_sale(
            w, sp, st, best_station, best_module, pod, &sale)) {
        world_cargo_pod_clear_module_tractor(w, pod_idx);
        (void)world_cargo_pod_set_player_tractor(
            w, pod_idx, tractor_player);
        return false;
    }
    sp->sold_pod_generation[pod_idx] = w->cargo_pod_generation[pod_idx];
    if (best_station == CORRIDOR_WORKS && frame_pod &&
        server_player_can_use_pubkey_persistence(sp) &&
        w->corridor_tows[pod_idx].generation == w->cargo_pod_generation[pod_idx] &&
        !memcmp(w->corridor_tows[pod_idx].pilot, sp->pubkey, 32)) {
        uint8_t contents[32];
        if (cargo_pod_ordered_manifest_digest(pod, contents) &&
            !memcmp(contents, w->corridor_tows[pod_idx].manifest, 32)) {
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_OPERATOR_POST, .player_id = sp->id,
                .operator_post = {.station = CORRIDOR_WORKS, .phase = CORRIDOR_POD_PAID},
            });
        }
    }
    memset(&w->corridor_tows[pod_idx], 0, sizeof(w->corridor_tows[pod_idx]));
    if (best_station >= 0 && best_station < MAX_STATIONS &&
        best_module >= 0 && best_module < MAX_MODULES_PER_STATION) {
        w->stations[best_station].modules[best_module].active_pulse = 1.0f;
    }
    return true;
}

static bool apply_fixed_anchor_pod_tow(cargo_pod_t *pod, vec2 source,
                                       vec2 source_velocity,
                                       const tractor_beam_t *beam, float dt) {
    if (!pod || !beam) return false;
    int hardpoint = cargo_pod_tow_hardpoint(pod);
    if (hardpoint < 0) {
        hardpoint = cargo_pod_select_hardpoint(pod, source);
        cargo_pod_set_tow_hardpoint(pod, hardpoint);
    }
    cargo_pod_align_tow_hardpoint(pod, hardpoint, source);
    vec2 offset = cargo_pod_hardpoint_offset(pod, hardpoint);
    tractor_link_t link = {
        .source = {
            .pos = source,
            .vel = &source_velocity,
            .inv_mass = 0.0f,
        },
        .target = {
            .pos = v2_add(pod->pos, offset),
            .vel = &pod->vel,
            .inv_mass = cargo_pod_inverse_mass(pod),
        },
        .beam = *beam,
    };
    return tractor_link_apply(&link, dt);
}

static void accept_unclaimed_press_input(
    world_t *w, cargo_pod_t *pod,
    const cargo_pod_module_tractor_link_t *link) {
    const int station = link->station_idx;
    if (pod->custody_station != 0 ||
        pod->commodity != COMMODITY_FERRITE_INGOT ||
        pod->tow_owner_principal.kind != ACTOR_PRINCIPAL_NONE ||
        pod->tow_owner_quarantine_record_id != 0 ||
        !actor_principal_is_canonical(&pod->tow_owner_principal) ||
        !cargo_pod_custody_charge_anchor_valid(pod) ||
        !cargo_pod_has_exact_manifest(pod, COMMODITY_FERRITE_INGOT) ||
        w->stations[station].modules[link->work_module].type != MODULE_FRAME_PRESS ||
        !cargo_pod_at_tractor_anchor(pod, link))
        return;

    const int origin = pod->manifest_units[0].origin_station;
    if (origin == station || !cargo_pod_manifest_origin_station(pod, origin))
        return;
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        const cargo_unit_t *unit = &pod->manifest_units[i];
        if (unit->recipe_id != RECIPE_SMELT) return;
        cargo_receipt_station_evaluation_t checked =
            cargo_receipt_evaluate_physical_origin_at_station(w, station, unit);
        if (!checked.accepted || checked.origin_station != origin) return;
        for (uint16_t j = 0; j < i; j++)
            if (memcmp(unit->pub, pod->manifest_units[j].pub, sizeof(unit->pub)) == 0)
                return;
    }
    cargo_pod_set_station_custody(pod, station);
}

/* Guide arriving frames around the relay. The final rack stays the only
 * valid destination for delivery and recipe consumption. */
static vec2 station_cargo_pull_target(const station_t *st, const cargo_pod_t *pod,
                                     const cargo_pod_module_tractor_link_t *link) {
    const station_module_t *module = &st->modules[link->module_idx];
    if (pod->commodity != COMMODITY_FRAME || module->type != MODULE_FURNACE ||
        module->ring != 1 || module->slot != 2 || !station_has_refinery_cluster(st) ||
        v2_dist_sq(pod->pos, link->anchor) <= 48.0f * 48.0f) return link->anchor;
    vec2 x = v2_from_angle(station_ring_rotation(st, 1));
    vec2 y = v2(-x.y, x.x);
    vec2 rel = v2_sub(pod->pos, st->pos);
    float along = v2_dot(rel, x), down = v2_dot(rel, y);
    if (down <= -60.0f) return link->anchor;
    float corner = along > -128.0f && down > 36.0f ? 122.0f : -112.0f;
    return v2_add(st->pos, v2_add(v2_scale(x, -162.0f), v2_scale(y, corner)));
}

void step_station_cargo_pod_tractors(world_t *w, float dt) {
    if (!w) return;

    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        if (cargo_pod_has_player_tractor(pod)) {
            (void)charge_station_owned_pod_if_due(w, i, pod);
            if (!cargo_pod_try_handoff_to_matching_hopper(w, i, pod)) {
                world_cargo_pod_clear_module_tractor(w, i);
                continue;
            }
        }
        if (!cargo_pod_has_module_tractor(pod))
            (void)cargo_pod_try_acquire_module_tractor(w, i, pod);
        else
            (void)cargo_pod_try_handoff_from_station_module(w, i, pod);

        cargo_pod_module_tractor_link_t resolved;
        if (!cargo_pod_current_module_tractor_link(w, pod, &resolved)) {
            world_cargo_pod_clear_module_tractor(w, i);
            continue;
        }
        accept_unclaimed_press_input(w, pod, &resolved);
        if (dt > 0.0f) {
            vec2 pull = station_cargo_pull_target(&w->stations[resolved.station_idx],
                                                 pod, &resolved);
            (void)apply_fixed_anchor_pod_tow(
                pod, pull, resolved.anchor_vel,
                &resolved.beam, dt);
            if (resolved.station_idx >= 0 &&
                resolved.station_idx < MAX_STATIONS &&
                resolved.work_module >= 0 &&
                resolved.work_module < MAX_MODULES_PER_STATION) {
                w->stations[resolved.station_idx]
                    .modules[resolved.work_module].active_pulse = 1.0f;
            }
        }
    }
}

static void cargo_pod_revalidate_module_tractor(world_t *w, int pod_idx,
                                                cargo_pod_t *pod) {
    if (!cargo_pod_has_module_tractor(pod)) return;
    if (!cargo_pod_current_module_tractor_link(w, pod, NULL))
        world_cargo_pod_clear_module_tractor(w, pod_idx);
}

static void publish_cargo_pod_module_tractor_interactions(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active || !cargo_pod_has_module_tractor(pod)) continue;

        cargo_pod_module_tractor_link_t resolved;
        if (!cargo_pod_current_module_tractor_link(w, pod, &resolved)) {
            world_cargo_pod_clear_module_tractor(w, i);
            continue;
        }
        int station_idx = resolved.station_idx;
        int module_idx = resolved.module_idx;
        if (station_idx < 0 || station_idx >= MAX_STATIONS ||
            module_idx < 0 || module_idx >= MAX_MODULES_PER_STATION) {
            continue;
        }

        const station_t *st = &w->stations[station_idx];
        if (module_idx >= st->module_count) continue;
        int hardpoint = cargo_pod_tow_hardpoint(pod);
        if (hardpoint < 0)
            hardpoint = cargo_pod_select_hardpoint(pod, resolved.anchor);
        vec2 target = cargo_pod_hardpoint_world(pod, hardpoint);
        float intensity = tractor_beam_range_fraction(
            resolved.anchor, target, &resolved.beam);
        if (intensity <= 0.0f) continue;
        vec2 emitter = resolved.anchor;
        (void)station_module_tractor_emitter(
            w, station_idx, module_idx, pod->pos, &emitter);

        sim_emit_interaction(w, (sim_interaction_t){
            .type = SIM_INTERACTION_TRACTOR_BEAM,
            .visual = SIM_INTERACTION_VISUAL_CARGO_POD_MODULE_TRACTOR,
            .commodity = pod->commodity < COMMODITY_COUNT
                ? (uint8_t)pod->commodity
                : (uint8_t)COMMODITY_COUNT,
            .source = {
                .type = SIM_INTERACTION_ENTITY_STATION_MODULE,
                .index = (int16_t)station_idx,
                .aux = (int16_t)module_idx,
            },
            .target = {
                .type = SIM_INTERACTION_ENTITY_CARGO_POD,
                .index = (int16_t)i,
                .aux = -1,
            },
            .source_pos = emitter,
            .target_pos = target,
            .range = resolved.beam.range,
            .intensity = intensity,
        });
    }
}

static void clear_cargo_pod_and_tow_refs(world_t *w, int pod_idx) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) return;
    world_cargo_pod_clear_tractor(w, pod_idx);
    memset(&w->cargo_pods[pod_idx], 0, sizeof(w->cargo_pods[pod_idx]));
}

static bool resolve_cargo_pod_circle_collision(world_t *w,
                                               int pod_idx,
                                               vec2 center,
                                               float radius,
                                               vec2 obstacle_vel) {
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS) return false;
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active) return false;

    vec2 outward = v2_sub(pod->pos, center);
    float hull_radius = cargo_pod_support_radius(pod, outward);

    sim_body_contact_t contact = sim_body_resolve_static_circle(
        (sim_body_t){
            .pos = &pod->pos, .vel = &pod->vel, .radius = hull_radius,
        }, center, radius, obstacle_vel, CARGO_POD_BOUNCE_SCALE, 1.0f);
    if (!contact.collided) return false;
    if (contact.closing_speed > CARGO_POD_BREAK_SPEED &&
        !w->player_only_mode) {
        clear_cargo_pod_and_tow_refs(w, pod_idx);
        return true;
    }
    return false;
}

static bool cargo_pod_near_station_collision_envelope(
    const cargo_pod_t *pod, const station_t *st) {
    float reach = station_collision_envelope_radius(st) + pod->radius;
    return v2_dist_sq(pod->pos, st->pos) <= reach * reach;
}

static bool resolve_cargo_pod_station_collisions(world_t *w, int pod_idx) {
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active)
        return false;

    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_collides(st)) continue;
        if (!cargo_pod_near_station_collision_envelope(pod, st)) continue;
        station_geom_t geom;
        station_build_geom(st, &geom);
        if (geom.has_core) {
            if (resolve_cargo_pod_circle_collision(
                    w, pod_idx, geom.core.center, geom.core.radius,
                    st->jostle_vel)) {
                return true;
            }
            if (!w->cargo_pods[pod_idx].active) return true;
        }
        for (int i = 0; i < geom.circle_count; i++) {
            const geom_circle_t *circle = &geom.circles[i];
            if (resolve_cargo_pod_circle_collision(
                    w, pod_idx, circle->center, circle->radius,
                    station_ring_point_velocity(st, circle->ring,
                                                circle->center))) {
                return true;
            }
            if (!w->cargo_pods[pod_idx].active) return true;
        }
        for (int i = 0; i < geom.corridor_count; i++) {
            const geom_corridor_t *cor = &geom.corridors[i];
            sim_body_contact_t contact = sim_body_resolve_corridor(
                sim_body_from_cargo_pod(pod), cor, st, pod,
                CARGO_POD_BOUNCE_SCALE, 1.0f);
            if (contact.closing_speed > CARGO_POD_BREAK_SPEED &&
                !w->player_only_mode) {
                clear_cargo_pod_and_tow_refs(w, pod_idx);
                return true;
            }
            if (!w->cargo_pods[pod_idx].active) return true;
        }
    }
    return false;
}

static bool resolve_cargo_pod_asteroid_collisions(world_t *w, int pod_idx) {
    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    if (!pod->active) return false;
    bool candidates[MAX_ASTEROIDS] = {0};
    const spatial_grid_t *grid = &w->asteroid_grid;
    if (!grid->entries || grid->overflow_count > 0) {
        /* Allocation failure is rare; keep collision behavior conservative. */
        for (int i = 0; i < MAX_ASTEROIDS; i++) candidates[i] = true;
    } else {
        int cx, cy;
        spatial_grid_cell(grid, pod->pos, &cx, &cy);
        for (int gy = cy - 1; gy <= cy + 1; gy++) {
            for (int gx = cx - 1; gx <= cx + 1; gx++) {
                const spatial_cell_t *cell = spatial_grid_lookup(grid, gx, gy);
                if (!cell) continue;
                for (uint16_t ci = 0; ci < cell->count; ci++) {
                    int asteroid_idx = cell->indices[ci];
                    if (asteroid_idx >= 0 && asteroid_idx < MAX_ASTEROIDS)
                        candidates[asteroid_idx] = true;
                }
            }
        }
    }
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!candidates[i]) continue;
        asteroid_t *a = &w->asteroids[i];
        if (!a->active) continue;
        if (resolve_cargo_pod_circle_collision(w, pod_idx, a->pos,
                                               a->radius, a->vel)) {
            return true;
        }
        if (!w->cargo_pods[pod_idx].active) return true;
    }
    return false;
}

static void resolve_cargo_pod_pair_collisions(world_t *w) {
    if (!w) return;
    for (int pass = 0; pass < 3; pass++) {
        bool candidates[MAX_CARGO_PODS][MAX_CARGO_PODS] = {{0}};
        int active_indices[MAX_CARGO_PODS];
        int active_count = 0;
        float max_radius = 0.0f;
        bool finite_bounds = true;
        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            const cargo_pod_t *pod = &w->cargo_pods[i];
            if (!pod->active) continue;
            active_indices[active_count++] = i;
            if (!isfinite(pod->pos.x) || !isfinite(pod->radius) ||
                pod->radius < 0.0f) {
                finite_bounds = false;
            } else if (pod->radius > max_radius) {
                max_radius = pod->radius;
            }
        }

        if (finite_bounds) {
            /* Stable insertion sort makes candidate generation independent
             * of libc and keeps equal-x pods in slot order. */
            for (int i = 1; i < active_count; i++) {
                int value = active_indices[i];
                int j = i - 1;
                while (j >= 0 &&
                       (w->cargo_pods[active_indices[j]].pos.x >
                            w->cargo_pods[value].pos.x ||
                        (w->cargo_pods[active_indices[j]].pos.x ==
                             w->cargo_pods[value].pos.x &&
                         active_indices[j] > value))) {
                    active_indices[j + 1] = active_indices[j];
                    j--;
                }
                active_indices[j + 1] = value;
            }
            for (int ai = 0; ai < active_count; ai++) {
                int a_idx = active_indices[ai];
                const cargo_pod_t *a = &w->cargo_pods[a_idx];
                for (int bi = ai + 1; bi < active_count; bi++) {
                    int b_idx = active_indices[bi];
                    const cargo_pod_t *b = &w->cargo_pods[b_idx];
                    float dx = b->pos.x - a->pos.x;
                    if (dx > a->radius + max_radius + 8.0f) break;
                    if (dx > a->radius + b->radius + 8.0f) continue;
                    int lo = a_idx < b_idx ? a_idx : b_idx;
                    int hi = a_idx < b_idx ? b_idx : a_idx;
                    candidates[lo][hi] = true;
                }
            }
        } else {
            for (int ai = 0; ai < active_count; ai++) {
                for (int bi = ai + 1; bi < active_count; bi++) {
                    int a_idx = active_indices[ai];
                    int b_idx = active_indices[bi];
                    int lo = a_idx < b_idx ? a_idx : b_idx;
                    int hi = a_idx < b_idx ? b_idx : a_idx;
                    candidates[lo][hi] = true;
                }
            }
        }

        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            cargo_pod_t *a = &w->cargo_pods[i];
            if (!a->active) continue;
            for (int j = i + 1; j < MAX_CARGO_PODS; j++) {
                if (!candidates[i][j]) continue;
                cargo_pod_t *b = &w->cargo_pods[j];
                if (!b->active) continue;

                vec2 ab = v2_sub(b->pos, a->pos);
                float d_sq = v2_len_sq(ab);
                float min_dist = cargo_pod_support_radius(a, ab) +
                                 cargo_pod_support_radius(b, ab) + 8.0f;
                if (d_sq >= min_dist * min_dist) continue;

                float d = 0.0f;
                vec2 n = v2(1.0f, 0.0f);
                if (d_sq > 0.1f) {
                    d = fixp_sqrtf(d_sq);
                    n = v2_scale(ab, 1.0f / d);
                } else {
                    float angle = (float)((i * 73 + j * 41 + pass * 29) % 360) *
                                  (PI_F / 180.0f);
                    n = v2_from_angle(angle);
                }

                float overlap = min_dist - d;
                vec2 shift = v2_scale(n, overlap * 0.5f + 0.75f);
                a->pos = v2_sub(a->pos, shift);
                b->pos = v2_add(b->pos, shift);

                float closing = v2_dot(v2_sub(b->vel, a->vel), n);
                if (closing < 0.0f) {
                    vec2 impulse = v2_scale(n, -closing * 0.62f);
                    a->vel = v2_sub(a->vel, impulse);
                    b->vel = v2_add(b->vel, impulse);
                }
            }
        }
    }
}

static void step_cargo_pods(world_t *w, float dt) {
    sim_world_integrate_bodies(w, SIM_BODY_PHASE_CARGO_PODS, dt);
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        if (pod->quantity == 0) {
            if (!cargo_pod_fold_shell_to_frame(pod))
                clear_cargo_pod_and_tow_refs(w, i);
            continue;
        }
        if (resolve_cargo_pod_station_collisions(w, i) ||
            resolve_cargo_pod_asteroid_collisions(w, i)) {
            continue;
        }
        if (pod->age > 30.0f && signal_strength_at(w, pod->pos) <= 0.001f) {
            clear_cargo_pod_and_tow_refs(w, i);
        }
    }
    resolve_cargo_pod_pair_collisions(w);
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        cargo_pod_t *pod = &w->cargo_pods[i];
        if (!pod->active) continue;
        cargo_pod_revalidate_module_tractor(w, i, pod);
    }
}

/* ---- Scaffold tow physics ---- */

/* Base tow cap at hull accel = 200 (the rough average of the hull
 * classes). The actual cap scales with the towing ship's accel so
 * a powerful engine can pull harder. */
static const float SCAFFOLD_TOW_SPEED_BASE = 55.0f;

/* Compute the effective tow speed cap for a ship hull. Engine
 * horsepower (accel) is the only input — bigger accel pulls the
 * scaffold faster. Floored at 30 so weak hulls can still move it. */
static float scaffold_tow_speed_cap(const hull_def_t *hull) {
    float scale = hull->accel / 200.0f;
    float cap = SCAFFOLD_TOW_SPEED_BASE * scale;
    if (cap < 30.0f) cap = 30.0f;
    if (cap > 180.0f) cap = 180.0f;
    return cap;
}

static float apply_scaffold_tow_physics(server_player_t *sp,
                                        scaffold_t *sc,
                                        float dt) {
    if (!sp || !sc) return 0.0f;
    float dist = v2_len(v2_sub(sp->ship->pos, sc->pos));

    /* Scaffolds use the same elastic ship tractor as fragments and cargo
     * pods. Their heavy feel comes from body drag and tow-speed limits,
     * not a second beam formula. */
    towable_body_t body = {
        .pos = &sc->pos,
        .vel = &sc->vel,
        .inv_mass = 1.0f,
    };
    ship_apply_body_tow(sp->ship, &body, dt);

    /* Body-specific drag and speed limit remain scaffold properties. */
    sc->vel = v2_scale(sc->vel, 1.0f / (1.0f + 3.0f * dt));

    /* Speed cap scaled by engine power. A miner (accel 300) tows
     * faster than a hauler (accel 140). Multiple ships pulling
     * the same scaffold can each contribute, but in practice the
     * primary tower's cap dominates. */
    float tow_cap = scaffold_tow_speed_cap(ship_hull_def(sp->ship));
    float spd = v2_len(sc->vel);
    if (spd > tow_cap)
        sc->vel = v2_scale(sc->vel, tow_cap / spd);

    /* Move scaffold */
    sim_body_integrate((sim_body_t){
        .pos = &sc->pos, .vel = &sc->vel, .radius = sc->radius,
    }, dt, 1.0f);
    return dist;
}

/* Simple release — scaffold floats loose. */
static void release_towed_scaffold(world_t *w, server_player_t *sp) {
    int idx = sp->ship->towed_scaffold;
    int player_idx = player_slot_for_ptr(w, sp);
    if (player_idx >= 0 && idx >= 0 && idx < MAX_SCAFFOLDS &&
        w->scaffolds[idx].active &&
        scaffold_tractor_player(&w->scaffolds[idx]) == player_idx) {
        w->scaffolds[idx].state = SCAFFOLD_LOOSE;
        world_scaffold_clear_tractor(w, idx);
    }
}

/* Intentional placement — snap to outpost or found new station.
 * If the player chose an explicit target via the placement reticle
 * (place_target_station >= 0), use that. Otherwise auto-snap. */
static void place_towed_scaffold(world_t *w, server_player_t *sp) {
    int idx = sp->ship->towed_scaffold;
    if (idx < 0 || idx >= MAX_SCAFFOLDS || !w->scaffolds[idx].active) return;
    scaffold_t *sc = &w->scaffolds[idx];

    /* Explicit target from client reticle */
    if (sp->input.place_target_station >= 0) {
        int s = sp->input.place_target_station;
        int ring = sp->input.place_target_ring;
        int slot = sp->input.place_target_slot;
        if (s >= 0 && s < MAX_STATIONS && station_is_active(&w->stations[s])) {
            station_t *st = &w->stations[s];
            if (station_placement_validate(
                    st, sc->module_type, ring, slot,
                    STATION_PLACEMENT_SCAFFOLD) == STATION_PLACEMENT_OK) {
                sc->state = SCAFFOLD_SNAPPING;
                sc->placed_station = s;
                sc->placed_ring = ring;
                sc->placed_slot = slot;
                sc->vel = v2(0.0f, 0.0f);
                world_scaffold_clear_tractor(w, idx);
                return;
            }
        }
    }

    /* Materialize a nearby planned station if scaffold is close to it.
     * Only a SIGNAL RELAY scaffold can found (or materialize) a
     * station — the relay IS the station's core, not just another
     * module. Other module types must be towed to an already-active
     * outpost and snapped into a ring slot. */
    if (sc->module_type == MODULE_SIGNAL_RELAY) {
        const float MATERIALIZE_RANGE = 600.0f;
        const float MATERIALIZE_RANGE_SQ = MATERIALIZE_RANGE * MATERIALIZE_RANGE;
        for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
            station_t *st = &w->stations[s];
            if (!st->planned) continue;
            if (v2_dist_sq(st->pos, sc->pos) > MATERIALIZE_RANGE_SQ) continue;
            /* Materialize: planned → scaffold-state */
            st->planned = false;
            st->scaffold = true;
            st->scaffold_progress = 0.0f;
            st->radius = OUTPOST_RADIUS;
            st->dock_radius = OUTPOST_DOCK_RADIUS;
            st->signal_range = OUTPOST_SIGNAL_RANGE;
            add_module_at(st, MODULE_DOCK, 0, 0xFF);
            /* The towed relay becomes the station's core relay below;
             * don't auto-add an extra one here. */
            rebuild_station_services(st);
            /* Generate supply contract for activation frames */
            for (int k = 0; k < MAX_CONTRACTS; k++) {
                if (contract_slot_available_for_post(
                        &w->contracts[k])) {
                    w->contracts[k] = (contract_t){
                        .active = true, .action = CONTRACT_TRACTOR,
                        .station_index = (uint8_t)s,
                        .commodity = COMMODITY_FRAME,
                        .quantity_needed = SCAFFOLD_MATERIAL_NEEDED,
                        .base_price = 23.0f,
                        .target_index = -1, .claimed_by = -1,
                    };
                    break;
                }
            }
            /* Try to find a planned slot matching the scaffold's type. */
            int chosen_ring = -1, chosen_slot = -1;
            for (int p = 0; p < st->placement_plan_count; p++) {
                if (st->placement_plans[p].type == sc->module_type) {
                    chosen_ring = st->placement_plans[p].ring;
                    chosen_slot = st->placement_plans[p].slot;
                    /* Remove the plan — it's being fulfilled */
                    for (int q = p; q < st->placement_plan_count - 1; q++)
                        st->placement_plans[q] = st->placement_plans[q + 1];
                    st->placement_plan_count--;
                    break;
                }
            }
            if (chosen_ring < 0 ||
                station_placement_validate(
                    st, sc->module_type, chosen_ring, chosen_slot,
                    STATION_PLACEMENT_SCAFFOLD) != STATION_PLACEMENT_OK) {
                chosen_ring = 1;
                chosen_slot = 0;
            }
            if (station_placement_validate(
                    st, sc->module_type, chosen_ring, chosen_slot,
                    STATION_PLACEMENT_SCAFFOLD) == STATION_PLACEMENT_OK) {
                commodity_t commodity = station_default_module_commodity(
                    st, sc->module_type);
                (void)station_module_append(
                    st, sc->module_type, (uint8_t)chosen_ring,
                    (uint8_t)chosen_slot, true, 0.0f, commodity);
            }
            world_scaffold_clear_tractor(w, idx);
            sc->active = false;
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_OUTPOST_PLACED,
                .player_id = sp->id,
                .outpost_placed = { .slot = s },
            });
            return;
        }
    }

    /* Auto-snap fallback: try to snap to a nearby outpost ring slot */
    for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        int ring, slot;
        if (find_nearest_open_slot(st, sc->pos, sc->module_type,
                                   &ring, &slot)) {
            sc->state = SCAFFOLD_SNAPPING;
            sc->placed_station = s;
            sc->placed_ring = ring;
            sc->placed_slot = slot;
            sc->vel = v2(0.0f, 0.0f);
            world_scaffold_clear_tractor(w, idx);
            return;
        }
    }

    /* Not near an outpost — found a new station if the towed kit is a
     * SIGNAL RELAY (only relays can found stations, per the founding
     * ritual: tow the seed, not every brick) and we're in signal
     * range. Other module types fall through and keep towing — they
     * need an existing outpost to snap to. */
    if (sc->module_type == MODULE_SIGNAL_RELAY
        && signal_strength_at(w, sc->pos) > 0.0f
        && can_place_outpost(w, sc->pos)) {
        int slot = -1;
        for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
            if (!station_exists(&w->stations[s])) { slot = s; break; }
        }
        if (slot >= 0) {
            if (slot >= w->station_count) w->station_count = slot + 1;
            station_t *st = &w->stations[slot];
            station_cleanup(st);
            memset(st, 0, sizeof(*st));
            (void)station_manifest_bootstrap(st);
            generate_outpost_name(st->name, sizeof(st->name), sc->pos, slot);
            st->pos = sc->pos;
            st->radius = OUTPOST_RADIUS;
            st->dock_radius = OUTPOST_DOCK_RADIUS;
            st->signal_range = OUTPOST_SIGNAL_RANGE;
            /* Layer B of #479: derive the outpost's Ed25519 identity
             * from the founder's pubkey + station name + planted tick.
             * Must run after the name is set (the name is part of the
             * derivation) and stays stable for the station's lifetime. */
            uint8_t founder_pubkey[32];
            bool founder_verified = server_player_copy_verified_pubkey(
                sp, founder_pubkey);
            station_authority_init_outpost(
                st, founder_pubkey, (uint64_t)(w->time * 128.0f));
            if (!world_ensure_station_actor_ids(w)) {
                station_cleanup(st);
                memset(st, 0, sizeof(*st));
                (void)station_manifest_bootstrap(st);
                return;
            }
            chain_log_health_set(st, CHAIN_HEALTH_FRESH, false, 0, NULL,
                                 "new outpost chain; no log events yet");
            outpost_record_planted(w, st, slot, founder_verified);
            /* Outpost is born under construction — needs frames delivered
             * to activate. The towed relay seed becomes the station's
             * core relay (added below); the dock comes pre-stamped. */
            st->scaffold = true;
            st->scaffold_progress = 0.0f;
            add_module_at(st, MODULE_DOCK, 0, 0xFF);
            /* Relay added by the founding-tow path below. */
            rebuild_station_services(st);
            /* Generate supply contract for the outpost activation frames */
            for (int k = 0; k < MAX_CONTRACTS; k++) {
                if (contract_slot_available_for_post(
                        &w->contracts[k])) {
                    w->contracts[k] = (contract_t){
                        .active = true, .action = CONTRACT_TRACTOR,
                        .station_index = (uint8_t)slot,
                        .commodity = COMMODITY_FRAME,
                        .quantity_needed = SCAFFOLD_MATERIAL_NEEDED,
                        .base_price = 23.0f,
                        .target_index = -1, .claimed_by = -1,
                    };
                    break;
                }
            }
            /* Queue the player's module scaffold — needs material delivery
             * after the outpost activates before the build timer starts. */
            if (st->module_count < MAX_MODULES_PER_STATION) {
                commodity_t commodity = station_default_module_commodity(
                    st, sc->module_type);
                (void)station_module_append(
                    st, sc->module_type, 1, 0, true, 0.0f, commodity);
            }
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_OUTPOST_PLACED,
                .outpost_placed = { .slot = slot },
            });
            world_scaffold_clear_tractor(w, idx);
            sc->active = false;
            return;
        }
    }
    /* Can't place here — do nothing, keep towing. Stamp a reason code
     * so the client can surface a useful notice ("out of signal range",
     * "needs a relay", etc.) instead of a silent fizzle. */
    uint8_t reject_reason;
    if (sc->module_type != MODULE_SIGNAL_RELAY) {
        reject_reason = ORDER_REJECT_SCAFFOLD_PLACEMENT_NEEDS_RELAY;
    } else if (signal_strength_unboosted(w, sc->pos) <= 0.0f) {
        reject_reason = ORDER_REJECT_SCAFFOLD_PLACEMENT_NO_SIGNAL;
    } else {
        /* In signal but can_place_outpost said no — most likely too
         * close to / overlapping an existing station, or no free slot. */
        bool free_slot = false;
        for (int s = 0; s < MAX_STATIONS; s++) {
            if (!station_exists(&w->stations[s])) { free_slot = true; break; }
        }
        reject_reason = free_slot
            ? ORDER_REJECT_SCAFFOLD_PLACEMENT_TOO_CLOSE
            : ORDER_REJECT_SCAFFOLD_PLACEMENT_NO_SLOT;
    }
    emit_event(w, (sim_event_t){
        .type = SIM_EVENT_ORDER_REJECTED,
        .player_id = sp->id,
        .order_rejected = { .reason = reject_reason },
    });
}

static void step_scaffold_tow(world_t *w, server_player_t *sp, float dt) {
    int idx = sp->ship->towed_scaffold;

    /* Validate existing tow */
    if (idx >= 0) {
        if (idx >= MAX_SCAFFOLDS || !w->scaffolds[idx].active ||
            w->scaffolds[idx].state != SCAFFOLD_TOWING) {
            world_tow_links_refresh(w);
            idx = -1;
        }
    }

    /* If towing a scaffold, apply spring physics */
    if (idx >= 0) {
        scaffold_t *sc = &w->scaffolds[idx];
        float tractor_r = ship_tractor_range(sp->ship);
        float dist = apply_scaffold_tow_physics(sp, sc, dt);

        /* If scaffold drifts too far (tractor broke), release */
        if (dist > tractor_r * 1.5f) {
            release_towed_scaffold(w, sp);
        }
        return;
    }

    /* Not towing — check if we can pick one up */
    if (!sp->ship->tractor_active) return;

    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        scaffold_t *sc = &w->scaffolds[i];
        if (!sc->active || sc->state != SCAFFOLD_LOOSE) continue;
        float d_sq = v2_dist_sq(sp->ship->pos, sc->pos);
        if (d_sq > SCAFFOLD_PICKUP_RANGE * SCAFFOLD_PICKUP_RANGE) continue;

        /* Attach */
        sc->state = SCAFFOLD_TOWING;
        if (world_scaffold_set_player_tractor(
                w, i, player_slot_for_ptr(w, sp)))
            return; /* one scaffold at a time */
        sc->state = SCAFFOLD_LOOSE;
    }
}

/* Find scan target (station module, cargo pod, NPC, or player) along beam ray.
 * Returns true if a scan target was found, populating sp->scan_* fields. */
static bool find_scan_target(world_t *w, server_player_t *sp, vec2 muzzle, vec2 forward) {
    float best_dist = MINING_RANGE;
    sp->scan_target_type = INSPECT_TARGET_NONE;
    sp->scan_target_index = -1;
    sp->scan_module_index = -1;

    /* Each circle-target test reuses the same laser_ray. We compare the
     * `along` distance returned by laser_target_in_beam against best_dist
     * manually rather than tightening the ray's range each time, so a
     * larger target whose center sits past best_dist but whose radius
     * extends within still has a chance to register — preserving the
     * legacy behavior where best_dist gated on projected-center distance. */
    laser_ray_t ray = {
        .source_pos = muzzle, .source_dir = forward,
        .range = MINING_RANGE, .cone_half_angle = 0.0f,
    };

    /* Check station modules */
    for (int si = 0; si < MAX_STATIONS; si++) {
        const station_t *st = &w->stations[si];
        if (st->signal_range <= 0.0f) continue;
        /* Check core */
        vec2 hit; float along;
        if (laser_target_in_beam(&ray, st->pos, st->radius, &hit, &along)
            && along < best_dist) {
            best_dist = along;
            sp->scan_target_type = 1;
            sp->scan_target_index = si;
            sp->scan_module_index = -1; /* core */
            sp->beam_end = hit;
        }
        float reach = best_dist + station_collision_envelope_radius(st);
        if (v2_dist_sq(st->pos, muzzle) > reach * reach) continue;
        station_geom_t geom;
        station_build_corridors(st, &geom);
        for (int i = 0; i < geom.corridor_count; i++) {
            const geom_corridor_t *arm = &geom.corridors[i];
            vec2 axis = v2_sub(arm->b, arm->a);
            vec2 normal = v2_norm(v2(-axis.y, axis.x));
            float rate = v2_dot(forward, normal);
            if (fabsf(rate) < 0.00001f) continue;
            float edge = rate < 0.0f ? STATION_CORRIDOR_HW : -STATION_CORRIDOR_HW;
            float t = (edge - v2_dot(v2_sub(muzzle, arm->a), normal)) / rate;
            if (t < 0.0f || t >= best_dist) continue;
            vec2 point = v2_add(muzzle, v2_scale(forward, t));
            float projection = v2_dot(v2_sub(point, arm->a), axis);
            if (projection < 0.0f || projection > v2_len_sq(axis)) continue;
            best_dist = t;
            sp->scan_target_type = INSPECT_TARGET_STATION;
            sp->scan_target_index = si;
            sp->scan_module_index = -1;
            sp->beam_end = point;
        }
        /* Check individual modules */
        for (int mi = 0; mi < st->module_count; mi++) {
            if (st->modules[mi].scaffold) continue;
            vec2 mp = module_world_pos_ring(st, st->modules[mi].ring, st->modules[mi].slot);
            vec2 mod_hit; float mod_along;
            if (laser_target_in_beam(&ray, mp, STATION_MODULE_COL_RADIUS, &mod_hit, &mod_along)
                && mod_along < best_dist) {
                best_dist = mod_along;
                sp->scan_target_type = 1;
                sp->scan_target_index = si;
                sp->scan_module_index = mi;
                sp->beam_end = mod_hit;
            }
        }
    }

    /* Check towable cargo pods. Crates are deliberately small on-screen, so
     * give the scan ray a slight practical margin while still ranking by
     * actual hit distance. */
    for (int ci = 0; ci < MAX_CARGO_PODS; ci++) {
        const cargo_pod_t *pod = &w->cargo_pods[ci];
        if (!pod->active) continue;
        float scan_r = fmaxf(10.0f, pod->radius * 0.95f + 4.0f);
        vec2 hit; float along;
        if (laser_target_in_beam(&ray, pod->pos, scan_r, &hit, &along)
            && along < best_dist) {
            best_dist = along;
            sp->scan_target_type = INSPECT_TARGET_CARGO_POD;
            sp->scan_target_index = ci;
            sp->scan_module_index = -1;
            sp->beam_end = hit;
        }
    }

    /* Check NPC ships */
    for (int ni = 0; ni < MAX_NPC_SHIPS; ni++) {
        const npc_ship_t *npc = &w->npc_ships[ni];
        if (!npc->active) continue;
        float npc_r = npc_hull_def(npc)->render_scale * 16.0f;
        vec2 hit; float along;
        if (laser_target_in_beam(&ray, npc->ship->pos, npc_r, &hit, &along)
            && along < best_dist) {
            best_dist = along;
            sp->scan_target_type = 2;
            sp->scan_target_index = ni;
            sp->scan_module_index = -1;
            sp->beam_end = hit;
        }
    }

    /* Check other players */
    for (int pi = 0; pi < MAX_PLAYERS; pi++) {
        const server_player_t *other = &w->players[pi];
        if (!server_player_is_gameplay_ready(other) || other->id == sp->id) continue;
        float pr = ship_hull_def(other->ship)->ship_radius;
        vec2 hit; float along;
        if (laser_target_in_beam(&ray, other->ship->pos, pr, &hit, &along)
            && along < best_dist) {
            best_dist = along;
            sp->scan_target_type = 3;
            sp->scan_target_index = pi;
            sp->scan_module_index = -1;
            sp->beam_end = hit;
        }
    }

    return sp->scan_target_type != INSPECT_TARGET_NONE;
}

static bool player_claim_fracture_contracts_for_target(
    world_t *w,
    const server_player_t *sp,
    int asteroid_index) {
    if (!w || !sp || asteroid_index < 0 ||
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
        staged_claims[count] = *contract;
        if (!contract_ownership_try_claim_player(
                &staged_claims[count], w, sp->id)) {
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

static void step_mining_system(world_t *w, server_player_t *sp, float dt, bool mining, vec2 forward, float cached_signal) {
    /* Beam state is server-authoritative — client prediction must NOT touch it.
     * Server PLAYER_STATE messages set beam_active/start/end/hit fields directly.
     * This matters for autopilot (server drives intent.mine, client's intent is false)
     * and for future combat prediction. */
    if (w->player_only_mode) return;

    sp->beam_active = false;
    sp->beam_hit = false;
    sp->beam_ineffective = false;
    sp->scan_active = false;
    if (!mining) return;

    vec2 muzzle = ship_muzzle(sp->ship->pos, sp->ship->angle, sp->ship);
    sp->beam_active = true;
    sp->beam_start = muzzle;

    if (sp->hover_asteroid >= 0) {
        asteroid_t *a = &w->asteroids[sp->hover_asteroid];
        if (!a->active || asteroid_is_collectible(a)) {
            sp->hover_asteroid = -1;
            a = NULL;
        }
        if (a == NULL) {
            if (find_scan_target(w, sp, muzzle, forward)) {
                sp->scan_active = true;
                sp->beam_hit = true;
            } else {
                sp->beam_end = v2_add(muzzle, v2_scale(forward, MINING_RANGE));
            }
            return;
        }
        /* Shared mining-beam kernel: range/cone/tier/signal/damage all
         * applied identically here as in NPC fire. Player owns
         * hover_asteroid acquisition (cone search + manual hint), the
         * helper owns "given that target, what does one tick do?" */
        float aim_slack = 0.0f;
        if (sp->input.mining_target_hint == sp->hover_asteroid &&
            hinted_target_in_mining_cone(muzzle, forward, a)) {
            aim_slack = 12.0f;
        }
        if ((aim_slack > 0.0f ||
             sim_mining_target_hit(
                 muzzle, forward, a, NULL, NULL)) &&
            !player_claim_fracture_contracts_for_target(
                w, sp, sp->hover_asteroid)) {
            sp->beam_end =
                v2_add(muzzle, v2_scale(forward, MINING_RANGE));
            sp->beam_ineffective = true;
            return;
        }
        mining_beam_t mb = sim_mining_beam_step_with_aim_slack(w, muzzle, forward,
            sp->hover_asteroid, sp->ship->mining_level,
            ship_mining_rate(sp->ship), signal_mining_efficiency(cached_signal),
            (int8_t)sp->id, dt, aim_slack);
        sp->beam_end = mb.beam_end;
        sp->beam_hit = mb.hit;
        sp->beam_ineffective = mb.ineffective;
        if (mb.fired)
            emit_event(w, (sim_event_t){.type = SIM_EVENT_MINING_TICK, .player_id = sp->id});
        if (mb.fractured)
            sp->ship->stat_asteroids_fractured++;
    } else {
        /* No asteroid target — check for scan targets */
        if (find_scan_target(w, sp, muzzle, forward)) {
            sp->scan_active = true;
            sp->beam_hit = true;
        } else {
            sp->beam_end = v2_add(muzzle, v2_scale(forward, MINING_RANGE));
        }
    }
}

/* --- Economy ledger helpers --- */

/* Find or create a ledger entry for a player at a station.
 * When the 16-slot table is full, evict the entry with the smallest
 * lifetime_supply (the least-active contributor). Their balance is
 * dropped on eviction; since pool is derived from -Σ(balance),
 * removing an entry naturally absorbs its balance back into the
 * station's net issuance. */
/* Find or create a ledger entry keyed by player pubkey (#257 #479).
 * Ledger entries are now keyed by Ed25519 pubkey (32B) instead of
 * session token (8B), so relationships survive token rotation. */
int ledger_find_or_create_by_pubkey(station_t *st, const uint8_t pubkey[32]) {
    if (!pubkey) return -1;
    /* Check if all zeros — anonymous player without registered identity */
    bool is_zero = true;
    for (int j = 0; j < 32; j++) {
        if (pubkey[j] != 0) {
            is_zero = false;
            break;
        }
    }
    if (is_zero) return -1;

    for (int i = 0; i < st->ledger_count; i++) {
        if (memcmp(st->ledger[i].player_pubkey, pubkey, 32) == 0) return i;
    }
    int idx;
    if (st->ledger_count < STATION_LEDGER_MAX) {
        idx = st->ledger_count++;
    } else {
        /* Prefer reclaiming an empty/inert entry; never discard a funded
         * ledger because that destroys spendable station-local credits. */
        int evict = -1;
        float worst = 0.0f;
        for (int i = 0; i < STATION_LEDGER_MAX; i++) {
            if (st->ledger[i].balance > 0.01f) continue;
            if (evict < 0 || st->ledger[i].lifetime_supply < worst) {
                worst = st->ledger[i].lifetime_supply;
                evict = i;
            }
        }
        if (evict < 0) return -1;
        idx = evict;
    }
    memcpy(st->ledger[idx].player_pubkey, pubkey, 32);
    st->ledger[idx].balance = 0.0f;
    st->ledger[idx].lifetime_supply = 0.0f;
    st->ledger[idx].first_dock_tick = 0;
    st->ledger[idx].last_dock_tick = 0;
    st->ledger[idx].total_docks = 0;
    st->ledger[idx].lifetime_ore_units = 0;
    st->ledger[idx].lifetime_credits_in = 0;
    st->ledger[idx].lifetime_credits_out = 0;
    st->ledger[idx].top_commodity = 0;
    memset(st->ledger[idx]._pad, 0, 3);
    return idx;
}

/* Credit a player's ledger when they supply ore to a station.
 * Pays from the station's credit pool — pool may go negative (the
 * station carries the debt). Total system credits are still conserved.
 * Returns the actual amount credited so callers can emit accurate +N
 * events. Token form runs through the pseudo-pubkey shim so legacy
 * callers stay working. */
float ledger_credit_supply_amount(station_t *st, const uint8_t *token, float ore_value) {
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(token, pseudo);
    return ledger_credit_supply_amount_by_pubkey(st, pseudo, ore_value);
}

void ledger_credit_supply(station_t *st, const uint8_t *token, float ore_value) {
    (void)ledger_credit_supply_amount(st, token, ore_value);
}

/* Hail: report station-local balance (informational -- no withdrawal).
 *
 * H used to manufacture a nearest-rock FRACTURE contract when the player had
 * nothing claimed. That made scan feel like a fake quest generator: a station
 * could "ask" for a random ferrite rock near the player, then the client would
 * paint it yellow as if it were intentional work. Hail now only returns real
 * station-authored work that already exists on the board. */
static void player_snapshot_intelligence_reason(
    server_player_t *sp,
    const signal_intelligence_decision_reason_t *reason);

static int hail_find_station_work_contract(world_t *w, server_player_t *sp,
                                           int issuer_station,
                                           bool allow_delivery_pickup) {
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        contract_t *c = &w->contracts[i];
        if (c->active &&
            contract_ownership_matches_player(
                c, w, sp->id)) {
            if (c->action == CONTRACT_DELIVERY &&
                issuer_station == c->target_index &&
                allow_delivery_pickup) {
                (void)delivery_pickup_from_origin(w, sp, c, i);
            }
            return i;
        }
    }

    if (issuer_station < 0 || issuer_station >= MAX_STATIONS) return -1;

    int best_contract = -1;
    float best_score = 0.0f;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        contract_t *c = &w->contracts[i];
        if (!c->active) continue;
        bool station_matches = c->station_index == (uint8_t)issuer_station;
        if (c->action == CONTRACT_DELIVERY)
            station_matches = station_matches || c->target_index == issuer_station;
        if (!station_matches) continue;
        if (starter_refit_work_order_matches(c)) {
            if (!contract_ownership_is_open(c))
                continue;
        } else {
            contract_t staged_claim = *c;
            if (!contract_ownership_try_claim_player(
                    &staged_claim, w, sp->id)) {
                continue;
            }
        }

        float price_hint = isfinite(c->base_price) && c->base_price > 0.0f
            ? c->base_price : 1.0f;
        float score = 1.0f + price_hint * 0.01f;
        if (c->action == CONTRACT_TRACTOR) {
            commodity_t commodity = c->commodity;
            if (commodity < COMMODITY_RAW_ORE_COUNT) {
                for (int t = 0; t < sp->ship->towed_count; t++) {
                    int fi = sp->ship->towed_fragments[t];
                    if (fi < 0 || fi >= MAX_ASTEROIDS) continue;
                    asteroid_t *a = &w->asteroids[fi];
                    if (contract_fit_is_ok(contract_fit_fragment(c, a)))
                        score += 500.0f;
                }
            } else {
                int held = contract_fit_manifest_count(c, &sp->ship->manifest);
                if (held > 0) score += 700.0f + (float)held * 10.0f;
                else          score += 100.0f;
            }
        } else if (c->action == CONTRACT_FRACTURE) {
            int idx = c->target_index;
            if (idx < 0 || idx >= MAX_ASTEROIDS || !w->asteroids[idx].active)
                continue;
            float d = v2_len(v2_sub(w->asteroids[idx].pos, sp->ship->pos));
            score += 250.0f / fmaxf(1.0f, d / 1000.0f);
        } else if (c->action == CONTRACT_DELIVERY) {
            if (!delivery_contract_has_source(c)) continue;
            delivery_shipment_t *shipment =
                delivery_active_for_contract(w, sp, i);
            int origin = c->target_index;
            int destination = c->station_index;
            if (issuer_station == origin) {
                if (shipment && shipment->status == DELIVERY_SHIPMENT_DELIVERED) {
                    score += 1000.0f;
                } else if (!shipment) {
                    int stock = delivery_source_stock_count(&w->stations[origin], c);
                    if (stock <= 0) continue;
                    score += 800.0f + (float)stock * 10.0f;
                } else {
                    score += 100.0f;
                }
            } else if (issuer_station == destination) {
                if (!shipment || shipment->status != DELIVERY_SHIPMENT_PICKED_UP)
                    continue;
                score += 900.0f;
            } else {
                continue;
            }
        }

        if (score > best_score) {
            best_score = score;
            best_contract = i;
        }
    }

    if (best_contract >= 0) {
        contract_t *ct = &w->contracts[best_contract];
        if (ct->action == CONTRACT_DELIVERY &&
            issuer_station == ct->target_index) {
            if (allow_delivery_pickup)
                (void)delivery_pickup_from_origin(w, sp, ct, best_contract);
        } else if (!starter_refit_work_order_matches(ct)) {
            (void)contract_ownership_try_claim_player(
                ct, w, sp->id);
        }
        contract_summary_t summary = contract_summary_make(ct);
        knowledge_view_configure(&sp->ship->knowledge, SHIP_KNOWN_ITEM_CAP);
        (void)knowledge_view_insert_contract(&sp->ship->knowledge, &summary);
    }
    return best_contract;
}

static uint8_t hail_decision_mode_for_response(
    const server_player_t *sp,
    int station_idx) {
    if (!sp || station_idx < 0) return HAIL_DECISION_MODE_NONE;
    if (sp->docked && sp->current_station == station_idx)
        return HAIL_DECISION_MODE_DOCKED;
    if (sp->in_dock_range && sp->nearby_station == station_idx)
        return HAIL_DECISION_MODE_DOCK_RANGE;
    return HAIL_DECISION_MODE_SIGNAL_RANGE;
}

static void fill_hail_reason_event(
    sim_event_t *ev,
    const server_player_t *sp,
    const signal_intelligence_decision_reason_t *reason) {
    if (!ev || !reason || reason->task != SIGNAL_INTEL_TASK_HAIL_CHOICE)
        return;
    ev->hail_response.decision_flags = reason->flags;
    ev->hail_response.decision_source_id = reason->source_memory_id;
    ev->hail_response.decision_signal_quality = reason->signal_quality;
    ev->hail_response.decision_candidate_count =
        reason->candidate_count > 255 ? 255u : (uint8_t)reason->candidate_count;
    ev->hail_response.decision_mode =
        hail_decision_mode_for_response(sp, ev->hail_response.station);
}

static void emit_hail_miss(
    world_t *w,
    server_player_t *sp,
    const signal_intelligence_decision_reason_t *reason) {
    sim_event_t ev = {
        .type = SIM_EVENT_HAIL_RESPONSE,
        .player_id = sp->id,
        .hail_response = {
            .station = -1,
            .credits = -1.0f,
            .contract_index = -1,
        },
    };
    fill_hail_reason_event(&ev, sp, reason);
    emit_event(w, ev);
}

static void emit_station_hail_response(
    world_t *w,
    server_player_t *sp,
    int station_idx,
    const signal_intelligence_decision_reason_t *reason) {
    if (station_idx < 0 || station_idx >= MAX_STATIONS ||
        (!station_is_active(&w->stations[station_idx]) &&
         !(station_idx == SIGNAL_FREEPORT_STATION_INDEX &&
           station_provides_docking(&w->stations[station_idx])))) {
        emit_hail_miss(w, sp, reason);
        return;
    }

    delivery_clear_origin_proofs(w, sp, station_idx);

    float balance = server_player_can_use_pubkey_persistence(sp)
        ? ledger_balance_by_pubkey(&w->stations[station_idx], sp->pubkey)
        : ledger_balance(&w->stations[station_idx], sp->session_token);
    bool allow_delivery_pickup = sp->docked &&
        sp->current_station == station_idx;
    int contract_idx = hail_find_station_work_contract(
        w, sp, station_idx, allow_delivery_pickup);
    sim_event_t ev = {
        .type = SIM_EVENT_HAIL_RESPONSE,
        .player_id = sp->id,
        .hail_response = {
            .station = station_idx,
            .credits = balance,
            .contract_index = contract_idx,
        },
    };
    fill_hail_reason_event(&ev, sp, reason);
    emit_event(w, ev);
}

static void handle_hail(world_t *w, server_player_t *sp) {
    signal_intelligence_decision_reason_t reason;
    int station_idx = signal_intelligence_choose_hail_station_with_reason(
        w, sp, &reason);
    player_snapshot_intelligence_reason(sp, &reason);
    if (station_idx >= 0)
        emit_station_hail_response(w, sp, station_idx, &reason);
    else
        emit_hail_miss(w, sp, &reason);
}

static bool try_dock_from_range(world_t *w, server_player_t *sp) {
    if (!sp->in_dock_range || sp->nearby_station < 0 ||
        sp->nearby_station >= MAX_STATIONS) {
        return false;
    }

    const station_t *dock_st = &w->stations[sp->nearby_station];
    int berth = find_best_berth(w, dock_st, sp->nearby_station, sp->ship->pos);
    sp->dock_berth = berth;
    vec2 bp = dock_berth_pos(dock_st, berth);
    float d = v2_len(v2_sub(sp->ship->pos, bp));
    if (d <= DOCK_SNAP_DISTANCE) {
        dock_ship(w, sp);
    } else {
        sp->docking_approach = true;
    }
    return true;
}

static void step_station_interaction_system(world_t *w, server_player_t *sp, const input_intent_t *intent) {
    if (sp->docked && !player_claim_waiting_ship_asset(w, sp)) {
        return;
    }

    /* Order scaffold from shipyard: queues build + generates material contract */
    if (intent->buy_scaffold_kit && sp->docked && !w->player_only_mode) {
        module_type_t kit_type = intent->scaffold_kit_module;
        station_t *st = &w->stations[sp->current_station];
        if (!station_sells_scaffold(st, kit_type)) {
            emit_event(w, (sim_event_t){.type = SIM_EVENT_ORDER_REJECTED, .player_id = sp->id,
                .order_rejected = { .reason = ORDER_REJECT_SHIPYARD_NOT_SOLD }});
        } else if (st->pending_scaffold_count >= 4) {
            emit_event(w, (sim_event_t){.type = SIM_EVENT_ORDER_REJECTED, .player_id = sp->id,
                .order_rejected = { .reason = ORDER_REJECT_SHIPYARD_QUEUE_FULL }});
        } else if (!module_unlocked_for_player(sp->ship->unlocked_modules, kit_type)) {
            /* Tech tree gate: prereq not yet unlocked */
            emit_event(w, (sim_event_t){.type = SIM_EVENT_ORDER_REJECTED, .player_id = sp->id,
                .order_rejected = { .reason = ORDER_REJECT_SHIPYARD_LOCKED }});
        } else {
            float fee = (float)scaffold_order_fee(kit_type);
            bool can_afford = server_player_can_use_pubkey_persistence(sp) ?
                ledger_spend_by_pubkey(st, sp->pubkey, fee, sp->ship) :
                ledger_spend(st, sp->session_token, fee, sp->ship);
            if (!can_afford) {
                emit_event(w, (sim_event_t){.type = SIM_EVENT_ORDER_REJECTED, .player_id = sp->id,
                    .order_rejected = { .reason = ORDER_REJECT_SHIPYARD_NO_FUNDS }});
            } else {
                /* Tech tree: ordering this type unlocks any module that
                 * lists it as prerequisite. */
                sp->ship->unlocked_modules |= (1u << (uint32_t)kit_type);
                /* Queue pending scaffold */
                int idx = st->pending_scaffold_count++;
                st->pending_scaffolds[idx].type = kit_type;
                st->pending_scaffolds[idx].owner = (int8_t)sp->id;
                /* Generate supply contract for the material */
                commodity_t mat = module_build_material(kit_type);
                float needed = module_build_cost(kit_type);
                for (int k = 0; k < MAX_CONTRACTS; k++) {
                    if (contract_slot_available_for_post(
                            &w->contracts[k])) {
                        w->contracts[k] = (contract_t){
                            .active = true, .action = CONTRACT_TRACTOR,
                            .station_index = (uint8_t)sp->current_station,
                            .commodity = mat,
                            .quantity_needed = needed,
                            .base_price = st->base_price[mat] * 1.15f,
                            .target_index = -1, .claimed_by = -1,
                        };
                        break;
                    }
                }
                SIM_LOG("[sim] player %d ordered %s scaffold at station %d\n",
                        sp->id, module_type_name(kit_type), sp->current_station);
            }
        }
    }
    if (intent->commission_ship && sp->docked && !w->player_only_mode &&
        !shipyard_queue_ship_commission(w, sp->current_station, sp->id,
                                        intent->commission_hull_class)) {
        int station = sp->current_station;
        bool full = station >= 0 && station < MAX_STATIONS &&
                    w->stations[station].pending_ship_build_count >= 4;
        emit_event(w, (sim_event_t){.type = SIM_EVENT_ORDER_REJECTED, .player_id = sp->id,
            .order_rejected = { .reason = full ? ORDER_REJECT_SHIPYARD_QUEUE_FULL
                                                : ORDER_REJECT_GENERIC }});
    }
    /* Outpost / module placement via towed scaffold + reticle. */
    if (intent->place_outpost && !sp->docked && sp->ship->towed_scaffold >= 0) {
        place_towed_scaffold(w, sp);
        return;
    }
    if (intent->launch) {
        if (sp->docked) { launch_ship(w, sp); return; }
    } else if (intent->dock) {
        if (!sp->docked && try_dock_from_range(w, sp)) return;
    } else if (intent->interact) {
        if (sp->docked) { launch_ship(w, sp); return; }
        if (try_dock_from_range(w, sp)) return;
    }
    /* Cancel docking approach if player thrusts away */
    if (sp->docking_approach && (intent->thrust > 0.1f || intent->thrust < -0.1f)) {
        sp->docking_approach = false;
    }
    if (!sp->docked) return;
    delivery_clear_origin_proofs(w, sp, sp->current_station);
    station_t *docked_st = &w->stations[sp->current_station];
    if (intent->service_sell) {
        /* Deliver to scaffolds/modules first, then sell remaining.
         * Honor service_sell_only as a filter: when the player picks a
         * specific commodity row, scaffold/module delivery should not
         * eat unrelated build materials (e.g. selecting "deliver
         * ingots" must not silently pour frames into a scaffold). */
        commodity_t filter = intent->service_sell_only;
        bool deliver_frames = (filter == COMMODITY_COUNT) || (filter == COMMODITY_FRAME);
        if (deliver_frames) step_scaffold_delivery(w, sp);
        float build_payout = step_module_delivery(w, docked_st,
                                                  sp->current_station,
                                                  sp->ship, filter);
        if (build_payout > 0.01f) {
            int base_cr = (int)lroundf(build_payout);
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_SELL, .player_id = sp->id,
                .sell = { .station = sp->current_station,
                          .grade = (uint8_t)MINING_GRADE_COMMON,
                          .base_cr = base_cr,
                          .bonus_cr = 0,
                          .by_contract = 0 }});
            SIM_LOG("[sim] player %d delivered build materials for %.0f cr at %s\n",
                    sp->id, build_payout, docked_st->name);
        }
        try_sell_station_cargo(w, sp);
    }
    else if (intent->service_repair) try_repair_ship(w, sp);
    else if (intent->upgrade_mining) try_apply_ship_upgrade(w, sp, SHIP_UPGRADE_MINING);
    else if (intent->upgrade_hold)   try_apply_ship_upgrade(w, sp, SHIP_UPGRADE_HOLD);
    else if (intent->upgrade_tractor)try_apply_ship_upgrade(w, sp, SHIP_UPGRADE_TRACTOR);
    /* Buy visible station-owned crates. Trade is custody transfer: if no
     * dock-held pod exists, there is nothing physical for the dock to hand
     * to the ship. */
    if (intent->buy_product && !w->player_only_mode) {
        commodity_t c = intent->buy_commodity;
        SIM_LOG("[buy] player %d req c=%d grade=%d at station %d (produces=%d)\n",
                sp->id, (int)c, (int)intent->buy_grade,
                sp->current_station,
                (c >= COMMODITY_RAW_ORE_COUNT && c < COMMODITY_COUNT) ?
                    station_produces(docked_st, c) : -1);
        int physical_pod_buy = try_buy_station_market_pod(
            w, sp, docked_st, sp->current_station, c, intent->buy_grade,
            intent->buy_station_pod, intent->buy_station_pod_index);
        if (physical_pod_buy == 0)
            SIM_LOG("[buy] REJECT: no station-owned %s pod at %s dock\n",
                    commodity_short_name(c), docked_st->name);
    }
}

/* ================================================================== */
/* step_player -- one player per tick                                 */
/* ================================================================== */

/* Calculate signal interference from nearby objects.  Returns 0..1
 * where 0 = clean signal, 1 = maximum interference. */
static float calc_signal_interference(const world_t *w, const server_player_t *sp) {
    float interference = 0.0f;
    vec2 pos = sp->ship->pos;

    /* Other players — strong interference at close range */
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (!server_player_is_gameplay_ready(&w->players[i]) ||
            w->players[i].docked) continue;
        if (&w->players[i] == sp) continue;
        float dist_sq = v2_dist_sq(pos, w->players[i].ship->pos);
        if (dist_sq < 200.0f * 200.0f) {
            float d = fixp_sqrtf(dist_sq);
            float strength = (200.0f - d) / 200.0f;
            interference += strength * 0.5f;
        }
    }

    /* Large asteroids — mass creates interference */
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        const asteroid_t *a = &w->asteroids[i];
        if (!a->active || a->tier == ASTEROID_TIER_S) continue;
        float range = a->radius * 3.0f;
        float dist_sq = v2_dist_sq(pos, a->pos);
        if (dist_sq < range * range) {
            float d = fixp_sqrtf(dist_sq);
            float strength = (range - d) / range;
            float mass_factor = a->radius / 80.0f;  /* bigger = more interference */
            interference += strength * mass_factor * 0.15f;
        }
    }

    return clampf(interference, 0.0f, 0.7f);  /* cap at 70% interference */
}

/* Player autopilot extracted to sim_autopilot.c (#272 slice). */

static void player_snapshot_autopilot_teacher(world_t *w, server_player_t *sp) {
    if (!w || !sp) return;

    uint8_t allowed[SIGNAL_BRAIN_FLIGHT_ACTION_COUNT] = {0};
    int forward_blocked = 0;
    if (!signal_brain_build_flight_candidate_features(
            w,
            sp,
            sp->autopilot_teacher_features,
            allowed,
            &forward_blocked)) {
        return;
    }

    int action = signal_brain_flight_action_index_from_intent(&sp->input);
    if (action < 0 || action >= SIGNAL_BRAIN_FLIGHT_ACTION_COUNT) return;

    uint16_t allowed_mask = 0;
    for (int i = 0; i < SIGNAL_BRAIN_FLIGHT_ACTION_COUNT; i++) {
        if (allowed[i]) allowed_mask |= (uint16_t)(1u << i);
    }

    sp->autopilot_teacher_valid = 1u;
    sp->autopilot_teacher_forward_blocked = forward_blocked ? 1u : 0u;
    sp->autopilot_teacher_allowed_mask = allowed_mask;
    sp->autopilot_teacher_tick = w->tick;
    sp->autopilot_teacher_action = (int8_t)action;
    sp->autopilot_teacher_turn = (int8_t)(sp->input.turn < -0.01f ? -1 :
                                  sp->input.turn > 0.01f ? 1 : 0);
    sp->autopilot_teacher_thrust = (int8_t)(sp->input.thrust < -0.01f ? -1 :
                                    sp->input.thrust > 0.01f ? 1 : 0);
}

static void player_snapshot_intelligence_reason(
    server_player_t *sp,
    const signal_intelligence_decision_reason_t *reason) {
    if (!sp || !reason) return;

    if (reason->task == SIGNAL_INTEL_TASK_FLIGHT_CONTROL &&
        reason->selected_index >= 0) {
        sp->autopilot_decision_valid = 1u;
        sp->autopilot_decision_action = (uint8_t)reason->selected_index;
        sp->autopilot_decision_candidate_count =
            reason->candidate_count > 255
                ? 255u
                : (uint8_t)reason->candidate_count;
        sp->autopilot_decision_flags = reason->flags;
        sp->autopilot_decision_score = reason->selected_score;
        sp->autopilot_decision_neural_score = reason->neural_score;
        sp->autopilot_decision_route_risk = reason->route_risk;
        sp->autopilot_decision_signal_quality = reason->signal_quality;
        return;
    }

    if (reason->task == SIGNAL_INTEL_TASK_HAIL_CHOICE) {
        sp->hail_decision_valid = 1u;
        sp->hail_decision_station =
            reason->selected_index >= 0 ? (int8_t)reason->selected_index : -1;
        sp->hail_decision_candidate_count =
            reason->candidate_count > 255
                ? 255u
                : (uint8_t)reason->candidate_count;
        sp->hail_decision_flags = reason->flags;
        sp->hail_decision_score = reason->selected_score;
        sp->hail_decision_signal_quality = reason->signal_quality;
        sp->hail_decision_source_id = reason->source_memory_id;
    }
}

static void step_player(world_t *w, server_player_t *sp, float dt) {
    sp->autopilot_teacher_valid = 0u;
    sp->autopilot_teacher_allowed_mask = 0u;
    sp->autopilot_teacher_action = -1;
    sp->autopilot_decision_valid = 0u;
    sp->autopilot_decision_action = 0u;
    sp->autopilot_decision_candidate_count = 0u;
    sp->autopilot_decision_flags = 0u;
    sp->autopilot_decision_score = 0.0f;
    sp->autopilot_decision_neural_score = 0.0f;
    sp->autopilot_decision_route_risk = 0.0f;
    sp->autopilot_decision_signal_quality = 0.0f;
    sp->hail_decision_valid = 0u;
    sp->hail_decision_station = -1;
    sp->hail_decision_candidate_count = 0u;
    sp->hail_decision_flags = 0u;
    sp->hail_decision_score = 0.0f;
    sp->hail_decision_signal_quality = 0.0f;
    sp->hail_decision_source_id = 0ull;

    /* One-shot: toggle autopilot from network action. */
    if (sp->input.toggle_autopilot) {
        if (sp->autopilot_mode) {
            /* Turning OFF — always allowed. */
            sp->autopilot_mode = 0;
        } else {
            /* Turning ON — requires 80%+ signal. */
            float sig = signal_strength_at(w, sp->ship->pos);
            if (sig >= 0.80f) {
                sp->autopilot_mode = 1;
                if (ship_has_towed_fragments(sp->ship)) {
                    sp->autopilot_state = AUTOPILOT_STEP_RETURN_TO_REFINERY;
                } else {
                    sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
                }
                sp->autopilot_target = -1;
                sp->autopilot_timer = 0.0f;
            }
        }
        sp->input.toggle_autopilot = false;
    }

    /* Snapshot the network-provided continuous inputs BEFORE the autopilot
     * gets a chance to overwrite them. The MP server sub-steps at 120Hz
     * but parse_input only runs when a NET_MSG_INPUT arrives (~60Hz), so
     * sp->input is the last network state. The autopilot writes turn /
     * thrust / mine each tick to drive physics — without this snapshot,
     * the NEXT sub-step's manual-override check would see the autopilot's
     * own writes and cancel itself after one frame. We restore at the end
     * so sp->input continues to reflect "what the player actually pressed."
     */
    float net_turn   = sp->input.turn;
    float net_thrust = sp->input.thrust;
    bool  net_mine   = sp->input.mine;
    bool  net_tractor = sp->input.tractor_hold;
    int   net_target = sp->input.mining_target_hint;

    /* Autopilot requires 80%+ signal strength. If signal drops below
     * that threshold, disengage — the ship is too far from a relay. */
    if (sp->autopilot_mode && !w->player_only_mode) {
        float ap_sig = signal_strength_at(w, sp->ship->pos);
        if (ap_sig < 0.80f) {
            sp->autopilot_mode = 0;
            sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
            sp->autopilot_target = -1;
            emit_event(w, (sim_event_t){.type = SIM_EVENT_SIGNAL_LOST, .player_id = sp->id});
        }
    }

    /* Manual override: directional, mining, or tractor input cancels autopilot.
     * Checks the snapshot, NOT sp->input — autopilot writes don't count. */
    if (sp->autopilot_mode && !w->player_only_mode) {
        bool manual_input =
            fabsf(net_turn) > 0.01f ||
            fabsf(net_thrust) > 0.01f ||
            net_mine ||
            net_tractor ||
            sp->input.release_tow ||
            sp->input.reset;
        if (manual_input) {
            sp->autopilot_mode = 0;
            sp->autopilot_state = AUTOPILOT_STEP_FIND_TARGET;
            sp->autopilot_target = -1;
        } else {
            step_autopilot(w, sp, dt);
            signal_intelligence_decision_reason_t reason;
            if (signal_intelligence_drive_player_with_reason(
                    w, sp, dt, &reason)) {
                player_snapshot_intelligence_reason(sp, &reason);
            }
            player_snapshot_autopilot_teacher(w, sp);
        }
    }

    /* Consume each self-destruct request once, including docked arrivals. */
    if (sp->input.reset) {
        sp->input.reset = false;
        if (!sp->docked) {
            sp->ship->hull = 0.0f;
            emergency_recover_ship(w, sp);
            return;
        }
    }
    /* Mark that we still need to restore inputs at end of step_player */
    bool restore_net_input = sp->autopilot_mode != 0;

    sp->hover_asteroid = -1;
    sp->nearby_fragments = 0;
    sp->tractor_fragments = 0;

    /* In client prediction mode (player_only_mode) with autopilot,
     * zero local inputs so we don't fight the server's steering.
     * Motion physics (drag + position) still runs for smooth camera. */
    if (sp->autopilot_mode && w->player_only_mode) {
        sp->input.turn = 0.0f;
        sp->input.thrust = 0.0f;
        sp->input.mine = false;
    }

    if (!sp->docked) {
        /* Signal attenuation: scale controls by station signal strength */
        float sig = signal_strength_at(w, sp->ship->pos);
        bool in_signal = sig > 0.01f;
        if (sp->was_in_signal && !in_signal) {
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_SIGNAL_LOST, .player_id = sp->id,
            });
        }
        sp->was_in_signal = in_signal;
        float signal_scale = signal_control_scale(sig);
        float turn_input = sp->input.turn * signal_scale;
        float thrust_input = sp->input.thrust * signal_scale;

        /* Signal interference: nearby objects add noise to controls */
        float interference = calc_signal_interference(w, sp);
        if (interference > 0.01f) {
            /* Add jitter to controls proportional to interference.
             * Use a local RNG seeded from player position to avoid
             * mutating world RNG state (bug 47). */
            /* Bit-cast floats to uint32 to avoid UB from negative float→uint. */
            float rx = sp->ship->pos.x * 1000.0f, ry = sp->ship->pos.y * 1000.0f;
            uint32_t ux, uy;
            memcpy(&ux, &rx, sizeof(ux));
            memcpy(&uy, &ry, sizeof(uy));
            uint32_t local_rng = ux ^ uy ^ ((uint32_t)sp->id * 0x9E3779B9u);
            if (local_rng == 0) local_rng = 0xA341316Cu;
            local_rng ^= local_rng << 13; local_rng ^= local_rng >> 17; local_rng ^= local_rng << 5;
            float r1 = (float)(local_rng & 0x00FFFFFFu) / 16777215.0f;
            local_rng ^= local_rng << 13; local_rng ^= local_rng >> 17; local_rng ^= local_rng << 5;
            float r2 = (float)(local_rng & 0x00FFFFFFu) / 16777215.0f;
            float noise_turn = (r1 - 0.5f) * 2.0f * interference;
            float noise_thrust = (r2 - 0.5f) * 0.6f * interference;
            turn_input += noise_turn;
            thrust_input = clampf(thrust_input + noise_thrust, -1.0f, 1.0f);
        }

        vec2 forward = ship_forward(sp->ship->angle);
        step_ship_rotation(sp->ship, dt, turn_input);
        forward = ship_forward(sp->ship->angle);           /* refresh after rotation */
        bool boost = sp->input.boost && !sp->docked;
        if (boost) sp->boost_hold_timer += dt;
        else       sp->boost_hold_timer  = 0.0f;
        step_ship_thrust(sp->ship, dt, thrust_input, forward, boost, sp->boost_hold_timer,
                         sp->input.reverse_thrust);
        step_ship_boost_drain(w, sp, dt, boost, turn_input);
        step_ship_motion(sp->ship, dt, w, sig);
        /* Tow drag: each fragment adds drag, slowing the ship */
        int towed_fragments = ship_towed_fragment_count(sp->ship);
        if (towed_fragments > 0) {
            float tow_drag = 0.15f * (float)towed_fragments;
            sp->ship->vel = v2_scale(sp->ship->vel, 1.0f / (1.0f + tow_drag * dt));
        }
        int towed_pods = ship_towed_pod_count(sp->ship);
        if (towed_pods > 0) {
            float tow_drag = 0.22f * (float)towed_pods;
            sp->ship->vel = v2_scale(sp->ship->vel, 1.0f / (1.0f + tow_drag * dt));
        }
        /* Scaffold tow drag: heavy — ship feels the mass. Speed cap
         * scales with engine accel (so the ship and the scaffold are
         * limited by the same engine-coupled cap). */
        if (sp->ship->towed_scaffold >= 0) {
            sp->ship->vel = v2_scale(sp->ship->vel, 1.0f / (1.0f + 0.8f * dt));
            float tow_cap = scaffold_tow_speed_cap(ship_hull_def(sp->ship));
            float spd = v2_len(sp->ship->vel);
            if (spd > tow_cap)
                sp->ship->vel = v2_scale(sp->ship->vel, tow_cap / spd);
        }
        /* Prediction and server both run the same collision geometry so
         * obstacles feel solid immediately. The collision handlers suppress
         * damage/events/server-only dirtying while w->player_only_mode is set. */
        resolve_world_collisions(w, sp);
        update_docking_state(w, sp, dt);
        /* In client prediction mode (player_only_mode), skip station
         * interactions — the server is authoritative for dock/launch,
         * sell, repair, and upgrades.  This prevents snap-back flicker
         * when the client predicts an action before the server confirms. */
        if (!w->player_only_mode)
            step_station_interaction_system(w, sp, &sp->input);
        /* Undocked module interactions (laser-to-activate) */
        if (!sp->docked && sp->in_dock_range && sp->nearby_station >= 0 && !w->player_only_mode) {
            station_t *nearby_st = &w->stations[sp->nearby_station];
            if (sp->input.buy_product) {
                commodity_t c = sp->input.buy_commodity;
                int physical_pod_buy = try_buy_station_market_pod(
                    w, sp, nearby_st, sp->nearby_station, c,
                    sp->input.buy_grade, sp->input.buy_station_pod,
                    sp->input.buy_station_pod_index);
                if (physical_pod_buy == 0)
                    SIM_LOG("[buy] REJECT: no station-owned %s pod near %s\n",
                            commodity_short_name(c), nearby_st->name);
            }
            /* Repair is now passive while docked — no laser interaction needed */
        }
        if (!sp->docked) {
            update_targeting_state(w, sp, forward);
            step_mining_system(w, sp, dt, sp->input.mine, forward, sig);
            if (w->player_only_mode) {
                step_predicted_towed_body_forces(w, sp, dt);
            } else {
                /* Hold Space = tractor active; tap Space = release towed bodies. */
                drop_overstretched_tows(w, sp);
                bool fresh_press = !sp->ship->tractor_active;
                if (sp->input.release_tow) {
                    /* A release action can arrive on the one-shot lane before
                     * the continuous key-up packet clears tractor_hold. Future
                     * tick-scheduled movement packets can also retain the old
                     * hold bit, so fence it out of every packet already queued
                     * before this ordered release action. A genuinely new hold
                     * arrives after the release and is queued normally. */
                    sp->input.tractor_hold = false;
                    cancel_queued_tractor_holds(sp);
                    sp->ship->tractor_active = false;
                    release_towed_fragments(w, sp);
                    release_towed_pods(w, sp);
                    release_towed_scaffold(w, sp);
                } else {
                    sp->ship->tractor_active = sp->input.tractor_hold;
                }
                if (sp->ship->tractor_active) {
                    step_fragment_collection(w, sp, dt, fresh_press);
                    step_cargo_pod_collection(w, sp, dt, fresh_press);
                } else {
                    if (ship_has_towed_pods(sp->ship))
                        step_towed_pod_forces(w, sp, dt);
                }
                if (!sp->ship->tractor_active && ship_has_towed_fragments(sp->ship))
                    step_towed_fragment_forces(w, sp, dt);
                step_scaffold_tow(w, sp, dt);

                /* B while towing scaffold = place it (snap to outpost or found station) */
                if (sp->input.place_outpost && sp->ship->towed_scaffold >= 0) {
                    place_towed_scaffold(w, sp);
                    sp->input.place_outpost = false; /* consume the intent */
                }

                /* Laser-to-snap: firing at a scaffold triggers snap if near open slot */
                if (sp->input.mine && sp->beam_active) {
                    for (int si = 0; si < MAX_SCAFFOLDS; si++) {
                        scaffold_t *sc = &w->scaffolds[si];
                        if (!sc->active || sc->state != SCAFFOLD_LOOSE) continue;
                        float d_sq = v2_dist_sq(sp->beam_end, sc->pos);
                        if (d_sq > (sc->radius + 30.0f) * (sc->radius + 30.0f)) continue;
                        /* Hit — check if near a player outpost open slot */
                        for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
                            station_t *st = &w->stations[s];
                            if (!station_is_active(st)) continue;
                            int ring, slot;
                            if (find_nearest_open_slot(
                                    st, sc->pos, sc->module_type,
                                    &ring, &slot)) {
                                sc->state = SCAFFOLD_SNAPPING;
                                sc->placed_station = s;
                                sc->placed_ring = ring;
                                sc->placed_slot = slot;
                                sc->vel = v2(0.0f, 0.0f);
                                /* Release from tow if we were towing it */
                                if (sp->ship->towed_scaffold == si)
                                    world_scaffold_clear_tractor(w, si);
                                break;
                            }
                        }
                        break; /* only one scaffold per laser frame */
                    }
                }
            }
        }
    } else {
        bool launch_requested =
            !w->player_only_mode && (sp->input.launch || sp->input.interact);
        if (launch_requested)
            step_station_interaction_system(w, sp, &sp->input);
        if (sp->docked)
            update_docking_state(w, sp, dt);
        if (!launch_requested && !w->player_only_mode)
            step_station_interaction_system(w, sp, &sp->input);
        if (sp->docked)
            sync_docked_towed_pods(w, sp);
    }

    /* Hail: contact nearby station(s) and report station-local balance. */
    if (sp->input.hail) {
        handle_hail(w, sp);
    }

    /* --- Outpost planning: create → add → cancel (order matters) --- */

    /* 1. Create a planned outpost (server-side ghost).
     * Runs FIRST so a combined CREATE_AND_ADD op can resolve the
     * plan_station=-2 sentinel for the add_plan below. */
    int just_created_planned_station = -1;
    if (sp->input.create_planned_outpost && !w->player_only_mode) {
        vec2 pos = sp->input.planned_outpost_pos;
        int slot = outpost_plan_slot(w, pos);
        if (slot >= 0) {
            /* Faction-shared: only one planned outpost in the world at
             * a time. Clear the old blueprint only after the replacement
             * location has passed authoritative validation. */
            for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
                station_t *old = &w->stations[s];
                if (old->planned) {
                    SIM_LOG("[sim] player %d cancelled blueprint at slot %d (was owner %d)\n",
                        sp->id, s, old->planned_owner);
                    station_cleanup(old);
                    memset(old, 0, sizeof(*old));
                    (void)station_manifest_bootstrap(old);
                }
            }
            if (slot >= w->station_count) w->station_count = slot + 1;
            station_t *st = &w->stations[slot];
            station_cleanup(st);
            memset(st, 0, sizeof(*st));
            (void)station_manifest_bootstrap(st);
            generate_outpost_name(st->name, sizeof(st->name), pos, slot);
            st->pos = pos;
            st->planned = true;
            st->planned_owner = (int8_t)sp->id;
            /* Layer B of #479: stamp the outpost's keypair at
             * planning time. The founder's identity is locked in
             * here — even if a different player later supplies the
             * frames, the station's pubkey traces to the planner. */
            uint8_t founder_pubkey[32];
            bool founder_verified = server_player_copy_verified_pubkey(
                sp, founder_pubkey);
            station_authority_init_outpost(
                st, founder_pubkey,
                (uint64_t)(w->time * 128.0f));
            if (!world_ensure_station_actor_ids(w)) {
                station_cleanup(st);
                memset(st, 0, sizeof(*st));
                (void)station_manifest_bootstrap(st);
                return;
            }
            chain_log_health_set(st, CHAIN_HEALTH_FRESH, false, 0, NULL,
                                 "planned outpost chain; no log events yet");
            outpost_record_planted(w, st, slot, founder_verified);
            st->radius = 0.0f;
            st->dock_radius = 0.0f;
            st->signal_range = 0.0f;
            st->arm_count = 0;
            for (int r = 0; r < MAX_ARMS; r++) {
                st->arm_rotation[r] = 0.0f;
                st->ring_offset[r] = 0.0f;
                st->arm_speed[r] = 0.0f;
            }
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_OUTPOST_PLACED,
                .player_id = sp->id,
                .outpost_placed = { .slot = slot },
            });
            just_created_planned_station = slot;
            SIM_LOG("[sim] player %d created planned outpost at slot %d\n", sp->id, slot);
        }
    }

    /* 2. Add placement plan to a player outpost (active or planned).
     * plan_station=-2 is a sentinel: use the station just created above. */
    if (sp->input.add_plan && !w->player_only_mode) {
        int s = (sp->input.plan_station == -2 && just_created_planned_station >= 0)
                ? just_created_planned_station
                : (int)sp->input.plan_station;
        int ring = sp->input.plan_ring;
        int slot = sp->input.plan_slot;
        module_type_t type = sp->input.plan_type;
        if (s >= SIGNAL_FIRST_OUTPOST_INDEX && s < MAX_STATIONS && station_exists(&w->stations[s])
            && !w->stations[s].scaffold
            && ring >= 1 && ring <= STATION_NUM_RINGS
            && slot >= 0 && slot < STATION_RING_SLOTS[ring]
            && (int)type < MODULE_COUNT) {
            station_t *st = &w->stations[s];
            bool taken = false;
            for (int m = 0; m < st->module_count; m++)
                if (st->modules[m].ring == ring && st->modules[m].slot == slot) {
                    taken = true; break;
                }
            int existing = -1;
            for (int p = 0; p < st->placement_plan_count; p++) {
                if (st->placement_plans[p].ring == ring &&
                    st->placement_plans[p].slot == slot) {
                    existing = p; break;
                }
            }
            module_type_t distinct[PLAYER_PLAN_TYPE_LIMIT];
            int distinct_n = 0;
            for (int ss = 0; ss < MAX_STATIONS && distinct_n < PLAYER_PLAN_TYPE_LIMIT; ss++) {
                const station_t *sct = &w->stations[ss];
                for (int p = 0; p < sct->placement_plan_count; p++) {
                    if (sct == st && p == existing) continue;
                    module_type_t pt = sct->placement_plans[p].type;
                    bool dup = false;
                    for (int k = 0; k < distinct_n; k++)
                        if (distinct[k] == pt) { dup = true; break; }
                    if (!dup && distinct_n < PLAYER_PLAN_TYPE_LIMIT)
                        distinct[distinct_n++] = pt;
                }
            }
            bool already = false;
            for (int k = 0; k < distinct_n; k++)
                if (distinct[k] == type) { already = true; break; }
            bool over_cap = !already && distinct_n >= PLAYER_PLAN_TYPE_LIMIT;
            station_placement_status_t placement = station_placement_validate(
                st, type, ring, slot, STATION_PLACEMENT_PLAN);
            bool ring_unlocked = ring <= station_max_plannable_ring(st);
            bool type_unlocked = sp->ship && module_unlocked_for_player(
                sp->ship->unlocked_modules, type);
            if (!taken && !over_cap && ring_unlocked && type_unlocked &&
                placement == STATION_PLACEMENT_OK) {
                if (existing >= 0) {
                    st->placement_plans[existing].type = type;
                    st->placement_plans[existing].owner = (int8_t)sp->id;
                } else if (st->placement_plan_count < 8) {
                    int idx = st->placement_plan_count++;
                    st->placement_plans[idx].type = type;
                    st->placement_plans[idx].ring = (uint8_t)ring;
                    st->placement_plans[idx].slot = (uint8_t)slot;
                    st->placement_plans[idx].owner = (int8_t)sp->id;
                }
            }
        }
    }

    /* 3. Cancel a single plan slot (red/clear state). */
    if (sp->input.cancel_plan_slot && !w->player_only_mode) {
        int s = sp->input.cancel_plan_st;
        int ring = sp->input.cancel_plan_ring;
        int slot = sp->input.cancel_plan_sl;
        if (s >= SIGNAL_FIRST_OUTPOST_INDEX && s < MAX_STATIONS && station_exists(&w->stations[s])) {
            station_t *st = &w->stations[s];
            for (int p = 0; p < st->placement_plan_count; p++) {
                if (st->placement_plans[p].ring == ring &&
                    st->placement_plans[p].slot == slot) {
                    for (int q = p; q < st->placement_plan_count - 1; q++)
                        st->placement_plans[q] = st->placement_plans[q + 1];
                    st->placement_plan_count--;
                    break;
                }
            }
        }
    }

    /* 4. Cancel a planned outpost (faction-shared — anyone can cancel). */
    if (sp->input.cancel_planned_outpost && !w->player_only_mode) {
        int s = sp->input.cancel_planned_station;
        if (s >= SIGNAL_FIRST_OUTPOST_INDEX && s < MAX_STATIONS) {
            station_t *st = &w->stations[s];
            if (st->planned) {
                station_cleanup(st);
                memset(st, 0, sizeof(*st));
                (void)station_manifest_bootstrap(st);
                SIM_LOG("[sim] player %d cancelled planned outpost at slot %d\n", sp->id, s);
            }
        }
    }

    if (!sp->input.tractor_hold || sp->input.release_tow)
        memset(sp->sold_pod_generation, 0, sizeof(sp->sold_pod_generation));

    /* Clear one-shot action flags after the sim has consumed them. */
    sp->input.dock = false;
    sp->input.launch = false;
    sp->input.interact = false;
    sp->input.service_sell = false;
    sp->input.service_repair = false;
    sp->input.upgrade_mining = false;
    sp->input.upgrade_hold = false;
    sp->input.upgrade_tractor = false;
    sp->input.place_outpost = false;
    sp->input.buy_scaffold_kit = false;
    sp->input.commission_ship = false;
    sp->input.buy_product = false;
    sp->input.buy_station_pod = false;
    sp->input.hail = false;
    sp->input.release_tow = false;
    sp->input.add_plan = false;
    sp->input.create_planned_outpost = false;
    sp->input.cancel_planned_outpost = false;
    sp->input.cancel_plan_slot = false;

    /* Snapshot actual thrust state BEFORE restoring manual inputs.
     * This survives the restore so serialization and mirroring see it. */
    sp->actual_thrusting = (sp->input.thrust > 0.01f) && !sp->docked;

    /* Restore the network-provided continuous inputs so the autopilot's
     * per-tick writes don't leak into the next sub-step's manual-override
     * check. parse_input on the next NET_MSG_INPUT will overwrite these
     * with whatever the player is actually pressing. */
    if (restore_net_input) {
        sp->input.turn = net_turn;
        sp->input.thrust = net_thrust;
        sp->input.mine = net_mine;
        sp->input.tractor_hold = net_tractor;
        sp->input.mining_target_hint = net_target;
    }
}

/* step_asteroid_gravity → sim_physics.c
 * step_furnace_smelting → sim_production.c
 * resolve_asteroid_collisions → sim_physics.c
 * resolve_asteroid_station_collisions → sim_physics.c */

/* ================================================================== */
/* Contract system                                                    */
/* ================================================================== */

float contract_price(const contract_t *c) {
    /* Price escalates with age: +20% per 5 minutes, capped at +20% */
    float escalation = 1.0f + fminf(c->age / 300.0f, 1.0f) * 0.2f;
    return c->base_price * escalation;
}

static int contract_fracture_target_index(const world_t *w,
                                          const contract_t *ct)
{
    if (!w || !ct || ct->action != CONTRACT_FRACTURE) return -1;
    int idx = ct->target_index;
    if (idx >= 0 && idx < MAX_ASTEROIDS &&
        w->asteroids[idx].active &&
        contract_asteroid_target_matches(ct, &w->asteroids[idx])) {
        return idx;
    }
    if (!contract_target_pub_is_set(ct)) return -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (!w->asteroids[i].active) continue;
        if (contract_asteroid_target_matches(ct, &w->asteroids[i]))
            return i;
    }
    return -1;
}

static bool heritage_recipe_for_commodity(commodity_t c, recipe_id_t *out) {
    if (!out) return false;
    switch (c) {
        case COMMODITY_FERRITE_INGOT:
        case COMMODITY_CUPRITE_INGOT:
        case COMMODITY_CRYSTAL_INGOT:
            *out = RECIPE_SMELT;
            return true;
        case COMMODITY_FRAME:
            *out = RECIPE_FRAME_BASIC;
            return true;
        case COMMODITY_LASER_MODULE:
            *out = RECIPE_LASER_BASIC;
            return true;
        case COMMODITY_TRACTOR_MODULE:
            *out = RECIPE_TRACTOR_COIL;
            return true;
        case COMMODITY_REPAIR_KIT:
            *out = RECIPE_REPAIR_KIT_FAB;
            return true;
        case COMMODITY_ENGINE_MODULE:
            *out = RECIPE_ENGINE_BASIC;
            return true;
        default:
            return false;
    }
}

static void contract_require_recipe_provenance(contract_t *c, recipe_id_t recipe) {
    if (!c) return;
    c->proof_flags |= (uint8_t)(CONTRACT_PROOF_REQUIRE_PROOF |
                                CONTRACT_PROOF_REQUIRE_RECIPE);
    c->required_recipe_id = (uint16_t)recipe;
}

static bool delivery_contract_duplicate(const world_t *w, int origin, int dest,
                                        commodity_t commodity) {
    if (!w) return true;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        const contract_t *ct = &w->contracts[i];
        if (!ct->active || ct->action != CONTRACT_DELIVERY) continue;
        if (ct->target_index == origin &&
            ct->station_index == (uint8_t)dest &&
            ct->commodity == commodity) {
            return true;
        }
    }
    return false;
}

static int delivery_best_source_for_contract(const world_t *w,
                                             const contract_t *demand) {
    if (!w || !demand || demand->station_index >= MAX_STATIONS) return -1;
    int dest = demand->station_index;
    int best = -1;
    float best_score = 0.0f;
    contract_t fit = *demand;
    fit.action = CONTRACT_DELIVERY;
    for (int s = 0; s < MAX_STATIONS; s++) {
        if (s == dest) continue;
        const station_t *source = &w->stations[s];
        if (!station_exists(source)) continue;
        int stock = delivery_source_stock_count(source, &fit);
        if (stock <= 0) continue;
        float d = v2_len(v2_sub(source->pos, w->stations[dest].pos));
        float score = (float)stock * 1000.0f - d;
        if (best < 0 || score > best_score) {
            best = s;
            best_score = score;
        }
    }
    return best;
}

static void delivery_maybe_post_credit_contracts(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        const contract_t *demand = &w->contracts[i];
        if (!demand->active || demand->action != CONTRACT_TRACTOR) continue;
        if (demand->commodity < COMMODITY_RAW_ORE_COUNT) continue;
        if (demand->station_index >= MAX_STATIONS) continue;

        int free_slot = -1;
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            if (contract_slot_available_for_post(
                    &w->contracts[k])) {
                free_slot = k;
                break;
            }
        }
        if (free_slot < 0) return;

        int dest = demand->station_index;
        int origin = delivery_best_source_for_contract(w, demand);
        if (origin < 0) continue;
        if (delivery_contract_duplicate(w, origin, dest, demand->commodity))
            continue;

        contract_t fit = *demand;
        fit.action = CONTRACT_DELIVERY;
        fit.target_index = origin;
        int stock = delivery_source_stock_count(&w->stations[origin], &fit);
        if (stock <= 0) continue;
        int qty = (int)ceilf(demand->quantity_needed);
        if (qty <= 0) qty = 1;
        if (qty > stock) qty = stock;
        if (qty > 4) qty = 4;
        if (qty > MAX_DELIVERY_BOUND_CARGO) qty = MAX_DELIVERY_BOUND_CARGO;
        if (qty <= 0) continue;

        contract_t delivery = *demand;
        delivery.action = CONTRACT_DELIVERY;
        delivery.station_index = (uint8_t)dest;
        delivery.target_index = origin;
        delivery.quantity_needed = (float)qty;
        delivery.base_price = demand->base_price * 1.05f;
        delivery.age = 0.0f;
        delivery.claimed_by = -1;
        delivery.target_pos = w->stations[origin].pos;
        w->contracts[free_slot] = delivery;
    }
}

static bool station_black_market_contract_commodity(const station_t *st,
                                                    commodity_t c) {
    if (!st || !station_policy_accepts_contract_bound_cargo(st))
        return false;
    switch (c) {
        case COMMODITY_TRACTOR_MODULE:
        case COMMODITY_LASER_MODULE:
        case COMMODITY_CRYSTAL_INGOT:
        case COMMODITY_CUPRITE_INGOT:
        case COMMODITY_FERRITE_INGOT:
        case COMMODITY_FRAME:
            return true;
        default:
            return false;
    }
}

static bool station_black_market_contract_need(const station_t *st,
                                               int station_idx,
                                               float pool_factor,
                                               contract_t *out) {
    if (!st || !out || station_idx < 0 || station_idx >= MAX_STATIONS)
        return false;
    if (!station_policy_accepts_contract_bound_cargo(st))
        return false;

    static const struct {
        commodity_t commodity;
        float target;
    } wants[] = {
        { COMMODITY_TRACTOR_MODULE, 6.0f },
        { COMMODITY_LASER_MODULE,   6.0f },
        { COMMODITY_CRYSTAL_INGOT, 10.0f },
        { COMMODITY_CUPRITE_INGOT, 10.0f },
        { COMMODITY_FERRITE_INGOT, 10.0f },
        { COMMODITY_FRAME,         12.0f },
    };

    commodity_t best = COMMODITY_COUNT;
    float best_score = 0.0f;
    float best_deficit = 0.0f;
    float best_base = 0.0f;
    for (size_t i = 0; i < sizeof(wants) / sizeof(wants[0]); i++) {
        commodity_t c = wants[i].commodity;
        float target = wants[i].target;
        float stock = (float)station_finished_count(st, c);
        float deficit = target - stock;
        if (deficit <= 0.5f) continue;
        float base = st->base_price[c];
        if (!isfinite(base) || base <= 0.0f)
            base = station_buy_price(st, c);
        if (!isfinite(base) || base <= 0.0f)
            base = 1.0f;
        float shortage = deficit / fmaxf(1.0f, target);
        float score = base * (1.0f + shortage);
        if (score > best_score) {
            best_score = score;
            best = c;
            best_deficit = deficit;
            best_base = base;
        }
    }

    if (best == COMMODITY_COUNT)
        return false;

    int qty = (int)ceilf(best_deficit);
    if (qty < 1) qty = 1;
    if (qty > 12) qty = 12;

    float price = best_base * (1.20f + 0.40f * pool_factor);
    if (!isfinite(price) || price <= 0.0f)
        price = best_base;

    *out = (contract_t){
        .active = true,
        .action = CONTRACT_TRACTOR,
        .station_index = (uint8_t)station_idx,
        .commodity = best,
        .quantity_needed = (float)qty,
        .base_price = price,
        .target_index = -1,
        .claimed_by = -1,
    };
    return true;
}

static void step_contracts(world_t *w, float dt) {
    /* Age existing contracts and check fulfillment */
    for (int i = 0; i < MAX_CONTRACTS; i++) {
        if (!w->contracts[i].active) continue;
        bool starter_refit_order =
            starter_refit_work_order_matches(
                &w->contracts[i]);
        /* Defensive sanity sweep. Clamps any contract whose base_price
         * went non-finite or absurd (seen in WORK rows as "+??? cr" /
         * INT_MAX payouts). Also guards quantity_needed so a bad spawn
         * can't produce an x2147483648 cargo display. */
        float bp = w->contracts[i].base_price;
        if (!isfinite(bp) || bp <= 0.0f || bp > 10000.0f) {
            SIM_LOG("[sim] contract %d had bad base_price %.1f -> clamped to 1\n", i, bp);
            w->contracts[i].base_price = 1.0f;
        }
        float qn = w->contracts[i].quantity_needed;
        if (!isfinite(qn) || qn > 10000.0f ||
            (!starter_refit_order && qn <= 0.0f)) {
            w->contracts[i].quantity_needed = 1.0f;
        }
        w->contracts[i].age += dt;

        switch (w->contracts[i].action) {
        case CONTRACT_TRACTOR: {
            /*
             * The finite onboarding order is quota-driven. Ambient station
             * inventory must not satisfy it; only an authorized, trusted
             * player delivery decrements and closes its quantity.
             */
            if (starter_refit_order) break;
            if (w->contracts[i].station_index >= MAX_STATIONS) break;
            station_t *st = &w->stations[w->contracts[i].station_index];
            commodity_t c = w->contracts[i].commodity;

            /* Check if any scaffold module at this station still needs
             * this commodity — if so, close on scaffold progress, not
             * on the generic inventory threshold. */
            bool scaffold_needs = false;
            for (int m = 0; m < st->module_count; m++) {
                if (module_build_state(&st->modules[m]) != MODULE_BUILD_AWAITING_SUPPLY) continue;
                if (module_build_material(st->modules[m].type) != c) continue;
                scaffold_needs = true;
                break;
            }
            if (st->scaffold && c == COMMODITY_FRAME && scaffold_units_needed(st) > 0)
                scaffold_needs = true;

            if (scaffold_needs) {
                /* Close when ALL scaffolds needing this commodity are supplied */
                bool all_supplied = true;
                for (int m = 0; m < st->module_count; m++) {
                    if (!st->modules[m].scaffold) continue;
                    if (module_build_material(st->modules[m].type) != c) continue;
                    if (!module_is_fully_supplied(&st->modules[m])) { all_supplied = false; break; }
                }
                if (st->scaffold && c == COMMODITY_FRAME && scaffold_units_needed(st) > 0)
                    all_supplied = false;
                if (all_supplied) {
                    bool was_claimed =
                        contract_ownership_is_valid(
                            &w->contracts[i]) &&
                        w->contracts[i].
                            claimed_by_quarantine_record_id == 0 &&
                        (w->contracts[i].
                             claimed_by_principal.kind ==
                             ACTOR_PRINCIPAL_PLAYER ||
                         w->contracts[i].
                             claimed_by_principal.kind ==
                             ACTOR_PRINCIPAL_NPC);
                    w->contracts[i].active = false;
                    if (was_claimed)
                        emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE, .contract_complete.action = CONTRACT_TRACTOR});
                }
            } else {
                /* Non-construction: close once inventory reaches the
                 * commodity's actual buffer target. Bulk products use
                 * MAX_PRODUCT_STOCK hysteresis, kit inputs use the
                 * 12-unit shipyard target, and repair kits use their
                 * larger dock buffer. */
                station_supply_need_t supply = station_supply_need_for(st, c);
                if (supply.should_close) {
                    bool was_claimed =
                        contract_ownership_is_valid(
                            &w->contracts[i]) &&
                        w->contracts[i].
                            claimed_by_quarantine_record_id == 0 &&
                        (w->contracts[i].
                             claimed_by_principal.kind ==
                             ACTOR_PRINCIPAL_PLAYER ||
                         w->contracts[i].
                             claimed_by_principal.kind ==
                             ACTOR_PRINCIPAL_NPC);
                    w->contracts[i].active = false;
                    if (was_claimed)
                        emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE, .contract_complete.action = CONTRACT_TRACTOR});
                }
            }
            break;
        }
        case CONTRACT_FRACTURE: {
            /* Close when target asteroid is gone or index invalid */
            int idx = contract_fracture_target_index(w, &w->contracts[i]);
            bool target_gone = idx < 0;
            if (target_gone) {
                bool was_claimed =
                    contract_ownership_is_valid(
                        &w->contracts[i]) &&
                    w->contracts[i].
                        claimed_by_quarantine_record_id == 0 &&
                    (w->contracts[i].
                         claimed_by_principal.kind ==
                         ACTOR_PRINCIPAL_PLAYER ||
                     w->contracts[i].
                         claimed_by_principal.kind ==
                         ACTOR_PRINCIPAL_NPC);
                w->contracts[i].active = false;
                if (was_claimed)
                    emit_event(w, (sim_event_t){.type = SIM_EVENT_CONTRACT_COMPLETE, .contract_complete.action = CONTRACT_FRACTURE});
            } else if (idx != w->contracts[i].target_index) {
                w->contracts[i].target_index = idx;
                w->contracts[i].target_pos = w->asteroids[idx].pos;
            }
            /* Expire after 60 seconds if unfulfilled */
            if (w->contracts[i].active && w->contracts[i].age > 60.0f) w->contracts[i].active = false;
            break;
        }
        case CONTRACT_DELIVERY:
            if (contract_ownership_is_open(&w->contracts[i]) &&
                w->contracts[i].age > 600.0f)
                w->contracts[i].active = false;
            break;
        }
    }

    /* Generate up to TWO contracts per station: one ore, one non-ore.
     * Priority: scaffold modules > empty hoppers > empty ingot buffers.
     * Ore and production contracts can coexist at the same station. */
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        station_policy_refresh(st, s, w->tick);

        /* Check which contract types this station already has. The
         * kit-input slot tracks shipyard imports of frame / laser /
         * tractor commodities separately from the ingot / scaffold
         * production slot, so a shipyard that's already importing
         * ingots for its own fabs can ALSO be importing frames for
         * its kit fab. Without this split, Helios (which always has
         * some CU/CR ingot deficit) would never get a chance to ask
         * for frames — kit fab silently starved. */
        bool has_ore_contract = false;
        bool has_production_contract = false;
        bool has_kit_input_contract = false;
        bool has_black_market_contract = false;
        for (int k = 0; k < MAX_CONTRACTS; k++) {
            if (!w->contracts[k].active ||
                w->contracts[k].action != CONTRACT_TRACTOR ||
                w->contracts[k].station_index != s) {
                continue;
            }
            commodity_t cc = w->contracts[k].commodity;
            if (cc < COMMODITY_RAW_ORE_COUNT) {
                has_ore_contract = true;
            } else if (station_black_market_contract_commodity(st, cc)) {
                has_black_market_contract = true;
                has_production_contract = true;
            } else if (cc == COMMODITY_FRAME ||
                       cc == COMMODITY_LASER_MODULE ||
                       cc == COMMODITY_TRACTOR_MODULE) {
                has_kit_input_contract = true;
            } else {
                has_production_contract = true;
            }
        }
        if (has_ore_contract && has_production_contract && has_kit_input_contract) continue;

        /* Sovereign station can run negative; pool is informational, so
         * contract generation is no longer gated on solvency. The
         * pool_factor below still scales offer pricing — that's a
         * deliberate (and untouched) pricing dynamic, not a refusal. */

        /* Pool factor: rich stations offer better prices.
         * 0.2x at 1000 cr, 1.0x at 5000 cr, 1.5x at 10000+ cr */
        float pool_factor = station_credit_pool(st) / 5000.0f;
        if (pool_factor < 0.2f) pool_factor = 0.2f;
        if (pool_factor > 1.5f) pool_factor = 1.5f;

        /* Evaluate station's top need */
        contract_t need = {0};
        need.target_index = -1;
        need.claimed_by = -1;

        /* Priority 1: scaffold modules need ingots (production slot) */
        if (!has_production_contract) {
            for (int m = 0; m < st->module_count; m++) {
                if (!st->modules[m].scaffold) continue;
                float cost = module_build_cost(st->modules[m].type);
                float remaining = cost * (1.0f - module_supply_fraction(&st->modules[m]));
                if (remaining > 0.5f) {
                    commodity_t mat = module_build_material(st->modules[m].type);
                    float policy_mult = station_policy_trade_price_multiplier(st, mat);
                    need = (contract_t){
                        .active = true, .action = CONTRACT_TRACTOR,
                        .station_index = (uint8_t)s,
                        .commodity = mat,
                        .quantity_needed = remaining,
                        .base_price = st->base_price[mat] * 1.15f * pool_factor * policy_mult,
                        .target_index = -1, .claimed_by = -1,
                    };
                    break;
                }
            }
        }

        /* Priority 2: station scaffold needs frames (production slot) */
        if (!need.active && !has_production_contract && st->scaffold) {
            int remaining_units = scaffold_units_needed(st);
            if (remaining_units > 0) {
                float remaining = (float)remaining_units;
                float policy_mult = station_policy_trade_price_multiplier(st, COMMODITY_FRAME);
                need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = COMMODITY_FRAME,
                    .quantity_needed = remaining,
                    .base_price = 23.0f * pool_factor * policy_mult,
                    .target_index = -1, .claimed_by = -1,
                };
            }
        }

        /* Priority 3: ore chain with biggest useful deficit (ore slot).
         * Ore contracts are inventory-driven — fulfilled by fragment
         * smelting, not cargo delivery. quantity_needed is unused;
         * demand is gated by raw hopper room, refined output room, and
         * downstream product shortage. */
        if (!need.active && !has_ore_contract && station_has_module(st, MODULE_FURNACE)) {
            float worst_deficit = 0.0f;
            int worst_ore = -1;
            for (int c = 0; c < COMMODITY_RAW_ORE_COUNT; c++) {
                station_supply_need_t supply = station_supply_need_for(
                    st, (commodity_t)c);
                if (supply.should_open && supply.severity > worst_deficit) {
                    worst_deficit = supply.severity;
                    worst_ore = c;
                }
            }
            if (worst_ore >= 0) {
                /* Demand multiplier: 1.0× when at target, up to 1.5× at
                 * total starvation. Layered on top of pool_factor so a
                 * starved-but-broke station still posts a sensible
                 * price. */
                float dmult = (1.0f + 0.5f * worst_deficit) *
                              station_policy_trade_price_multiplier(
                                  st, (commodity_t)worst_ore);
                need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = (commodity_t)worst_ore,
                    .quantity_needed = 0.0f, /* inventory-driven, not delivery-driven */
                    .base_price = st->base_price[worst_ore] * pool_factor * dmult,
                    .target_index = -1, .claimed_by = -1,
                };
            }
        }

        /* Priority 4: ingot buffer deficit (production slot). Runs
         * BEFORE the dock kit-fab fallback because a station's own
         * production chain (e.g. Kepler smelting ferrite ingots into
         * frames) is upstream of, and feeds, the kit-fab demand. If
         * Kepler stops asking for ferrite ingots its frame press dries
         * up, and then Helios's kit fab dries up too. */
        if (!need.active && !has_production_contract) {
            struct { commodity_t ingot; bool needed; } checks[] = {
                { COMMODITY_FERRITE_INGOT, station_has_module(st, MODULE_FRAME_PRESS) },
                { COMMODITY_CRYSTAL_INGOT,
                  station_has_module(st, MODULE_LASER_FAB) ||
                  station_has_module(st, MODULE_ENGINE_FAB) },
                { COMMODITY_CUPRITE_INGOT,
                  station_has_module(st, MODULE_TRACTOR_FAB) ||
                  station_has_module(st, MODULE_ENGINE_FAB) },
            };
            float worst_deficit = 0.0f;
            int worst_idx = -1;
            for (int j = 0; j < 3; j++) {
                if (!checks[j].needed) continue;
                /* Don't import what we make ourselves. Helios has both
                 * FURNACE_CU and LASER_FAB, so the local furnace feeds
                 * the local fab — posting an import contract for the
                 * same ingot duplicates supply and shows up to players
                 * as "asking for what's already on the shelf". */
                if (station_produces(st, checks[j].ingot)) continue;
                /* Lifted threshold from 50% to 90%: at 50%, the chain
                 * stalled in steady-state because Prospect's FE shelf
                 * filled past cap before Kepler dropped low enough to
                 * trigger a contract. 90% keeps haulers moving while
                 * still gating contracts on actual demand. */
                station_supply_need_t supply = station_supply_need_for(
                    st, checks[j].ingot);
                if (supply.should_open && supply.deficit > worst_deficit) {
                    worst_deficit = supply.deficit;
                    worst_idx = j;
                }
            }
            if (worst_idx >= 0) {
                commodity_t ingot = checks[worst_idx].ingot;
                float dmult = station_demand_for(st, ingot).price_mult *
                              station_policy_trade_price_multiplier(st, ingot);
                need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = ingot,
                    .quantity_needed = worst_deficit,
                    .base_price = st->base_price[ingot] * 1.15f * pool_factor * dmult,
                    .target_index = -1, .claimed_by = -1,
                };
                contract_require_recipe_provenance(&need, RECIPE_SMELT);
            }
        }

        /* Priority 5: black-market demand. Pirate/off-relay stations
         * publish institutional "no questions" buy pressure for scarce
         * high-value finished goods. This is still an ordinary station
         * contract, so gossip, NPC haulers, player delivery, and station
         * authority all use the same path. */
        if (!need.active && !has_production_contract &&
            !has_black_market_contract) {
            (void)station_black_market_contract_need(
                st, s, pool_factor, &need);
        }

        /* Priority 6: shipyard kit-fab inputs. Lives in its own slot
         * so an ongoing ingot/scaffold contract doesn't starve it.
         * Helios always has some CU/CR ingot deficit; without this
         * split, the frame contract for kit-fab never gets posted. */
        contract_t kit_need = {0};
        kit_need.target_index = -1;
        kit_need.claimed_by = -1;
        if (!has_kit_input_contract && station_has_module(st, MODULE_SHIPYARD)) {
            const struct { commodity_t c; module_type_t producer; } kit_inputs[] = {
                { COMMODITY_FRAME,          MODULE_FRAME_PRESS  },
                { COMMODITY_LASER_MODULE,   MODULE_LASER_FAB    },
                { COMMODITY_TRACTOR_MODULE, MODULE_TRACTOR_FAB  },
                { COMMODITY_ENGINE_MODULE,  MODULE_ENGINE_FAB   },
            };
            float worst_deficit = 0.0f;
            int   worst_idx = -1;
            for (int j = 0; j < 4; j++) {
                if (station_has_module(st, kit_inputs[j].producer)) continue;
                station_supply_need_t supply = station_supply_need_for(
                    st, kit_inputs[j].c);
                if (supply.should_open && supply.deficit > worst_deficit) {
                    worst_deficit = supply.deficit;
                    worst_idx = j;
                }
            }
            if (worst_idx >= 0) {
                commodity_t mat = kit_inputs[worst_idx].c;
                float dmult = station_demand_for(st, mat).price_mult *
                              station_policy_trade_price_multiplier(st, mat);
                kit_need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = mat,
                    .quantity_needed = worst_deficit,
                    .base_price = (st->base_price[mat] > 0.0f
                                  ? st->base_price[mat] * 1.25f * pool_factor
                                  : 28.0f * pool_factor) * dmult,
                    .target_index = -1, .claimed_by = -1,
                };
                recipe_id_t recipe;
                if (heritage_recipe_for_commodity(mat, &recipe))
                    contract_require_recipe_provenance(&kit_need, recipe);
            }
        }

        /* Priority 6b: frame shells for a furnace. Every smelt builds its
         * ingot pod from one frame, so a refinery with no frame press (Prospect)
         * stops smelting once its frames run out. Ask for frames in the kit
         * slot, which a non-shipyard station leaves free. */
        if (!kit_need.active && !has_kit_input_contract &&
            !station_has_module(st, MODULE_SHIPYARD) &&
            station_has_module(st, MODULE_FURNACE)) {
            station_supply_need_t supply = station_supply_need_for(
                st, COMMODITY_FRAME);
            if (supply.should_open && supply.deficit > 0.0f) {
                float dmult = station_demand_for(st, COMMODITY_FRAME).price_mult *
                              station_policy_trade_price_multiplier(
                                  st, COMMODITY_FRAME);
                kit_need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = COMMODITY_FRAME,
                    .quantity_needed = supply.deficit,
                    .base_price = (st->base_price[COMMODITY_FRAME] > 0.0f
                                  ? st->base_price[COMMODITY_FRAME] * 1.25f * pool_factor
                                  : 28.0f * pool_factor) * dmult,
                    .target_index = -1, .claimed_by = -1,
                };
                recipe_id_t recipe;
                if (heritage_recipe_for_commodity(COMMODITY_FRAME, &recipe))
                    contract_require_recipe_provenance(&kit_need, recipe);
            }
        }

        /* Priority 7: kit imports at consumer-only stations. A station
         * with a dock but no shipyard (Prospect, future outposts) can't
         * mint kits — it needs them hauled in. Issue a TRACTOR contract
         * for REPAIR_KIT when the station's kit inventory falls below
         * 25% of cap. Players and NPC haulers can fulfill via the same
         * delivery loop that handles ingot/frame deliveries. */
        if (!need.active && !has_production_contract
            && station_has_module(st, MODULE_DOCK)
            && !station_has_module(st, MODULE_SHIPYARD)) {
            station_supply_need_t supply = station_supply_need_for(
                st, COMMODITY_REPAIR_KIT);
            if (supply.should_open) {
                float deficit = supply.deficit;
                float seed = st->base_price[COMMODITY_REPAIR_KIT] > 0.0f
                             ? st->base_price[COMMODITY_REPAIR_KIT]
                             : 6.0f;
                float dmult = station_demand_for(st, COMMODITY_REPAIR_KIT).price_mult *
                              station_policy_trade_price_multiplier(
                                  st, COMMODITY_REPAIR_KIT);
                need = (contract_t){
                    .active = true, .action = CONTRACT_TRACTOR,
                    .station_index = (uint8_t)s,
                    .commodity = COMMODITY_REPAIR_KIT,
                    .quantity_needed = deficit,
                    .base_price = seed * 1.5f * pool_factor * dmult,
                    .target_index = -1, .claimed_by = -1,
                };
                contract_require_recipe_provenance(&need, RECIPE_REPAIR_KIT_FAB);
            }
        }

        /* Post any contract we found a need for. `need` and `kit_need`
         * occupy separate slots, so a shipyard can simultaneously be
         * importing ingots for its fabs AND frames for its kit fab. */
        contract_t *to_post[2] = { NULL, NULL };
        int post_count = 0;
        if (need.active)     to_post[post_count++] = &need;
        if (kit_need.active) to_post[post_count++] = &kit_need;
        for (int p = 0; p < post_count; p++) {
            station_policy_apply_contract_origin_rules(st, to_post[p]);
            for (int k = 0; k < MAX_CONTRACTS; k++) {
                if (contract_slot_available_for_post(
                        &w->contracts[k])) {
                    w->contracts[k] = *to_post[p];
                    break;
                }
            }
        }
    }

}

/* ================================================================== */
/* Scaffolds: spawn + physics                                         */
/* ================================================================== */

static const float SCAFFOLD_RADIUS = 32.0f;

/* What commodity does a producer module output? Exposed (rather than
 * static) so tests can pin the mapping directly — driving it through
 * shipyard_intake_rate would need a full sim build-up for a 5-case
 * lookup. */
module_type_t producer_module_for_commodity(commodity_t c) {
    switch (c) {
        case COMMODITY_FRAME:         return MODULE_FRAME_PRESS;
        /* All ingot tiers come from commodity-tagged furnace instances. */
        case COMMODITY_FERRITE_INGOT:
        case COMMODITY_CUPRITE_INGOT:
        case COMMODITY_CRYSTAL_INGOT: return MODULE_FURNACE;
        case COMMODITY_ENGINE_MODULE: return MODULE_ENGINE_FAB;
        default:                      return MODULE_COUNT;
    }
}

/* Compute intake rate for a shipyard pulling a given commodity, based on
 * the station layout. Same-ring producers feed faster than cross-ring. */
static float shipyard_intake_rate(const station_t *st, int shipyard_idx, commodity_t mat) {
    module_type_t prod_type = producer_module_for_commodity(mat);
    if (prod_type == MODULE_COUNT) return 0.5f; /* unknown commodity, slow trickle */

    int yard_ring = st->modules[shipyard_idx].ring;
    int yard_slot = (int)st->modules[shipyard_idx].slot;
    float best_rate = 0.0f;
    for (int i = 0; i < st->module_count; i++) {
        if (i == shipyard_idx) continue;
        if (st->modules[i].scaffold) continue;
        if (st->modules[i].type != prod_type) continue;
        float rate;
        if (st->modules[i].ring == yard_ring) {
            /* Same ring: wrap-aware slot distance */
            int slots = STATION_RING_SLOTS[yard_ring];
            int d = abs((int)st->modules[i].slot - yard_slot);
            if (slots > 0 && d > slots / 2) d = slots - d;
            if (d < 1) d = 1;
            rate = 5.0f / (float)d;
        } else {
            /* Cross-ring: angular distance via base slot angles (rotation-independent) */
            float y_angle = TWO_PI_F * (float)yard_slot / (float)STATION_RING_SLOTS[yard_ring];
            float p_angle = TWO_PI_F * (float)st->modules[i].slot / (float)STATION_RING_SLOTS[st->modules[i].ring];
            float da = fabsf(y_angle - p_angle);
            if (da > PI_F) da = TWO_PI_F - da;
            float t = da / PI_F;
            rate = 3.0f - t * 2.5f;
        }
        if (rate > best_rate) best_rate = rate;
    }
    return best_rate > 0.0f ? best_rate : 0.5f;
}

/* Find an existing nascent scaffold being built at this station, if any. */
static int find_nascent_scaffold(const world_t *w, int station_idx) {
    return station_nascent_scaffold_index(w->scaffolds, MAX_SCAFFOLDS,
                                          station_idx);
}

static void clear_loose_cargo_pod(cargo_pod_t *pod) {
    if (!pod) return;
    memset(pod, 0, sizeof(*pod));
    cargo_pod_clear_tractor(pod);
}

bool cargo_pod_take_manifest_unit(cargo_pod_t *pod,
                                  commodity_t commodity,
                                  cargo_unit_t *out_unit) {
    if (!out_unit || !cargo_pod_has_exact_manifest(pod, commodity))
        return false;
    if (!cargo_pod_custody_charge_anchor_valid(pod) ||
        pod->custody_charge_total > 0) {
        return false;
    }
    uint16_t unit_idx = (uint16_t)(pod->manifest_count - 1u);
    *out_unit = pod->manifest_units[unit_idx];
    memset(&pod->manifest_units[unit_idx], 0,
           sizeof(pod->manifest_units[unit_idx]));
    pod->manifest_count--;
    pod->quantity--;
    if (pod->manifest_count == 0 &&
        !cargo_pod_fold_shell_to_frame(pod))
        clear_loose_cargo_pod(pod);
    return true;
}

static bool shipyard_chainless_unit_trusted(const world_t *w,
                                            int station_idx,
                                            const cargo_pod_t *pod,
                                            const cargo_unit_t *unit) {
    if (!w || !unit || station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS || !pod) {
        return false;
    }
    if (unit->origin_station != (uint8_t)station_idx &&
        cargo_pod_custody_station(pod) != station_idx) {
        return false;
    }
    cargo_receipt_station_evaluation_t evaluated =
        cargo_receipt_evaluate_physical_origin_at_station(
            w, station_idx, unit);
    return evaluated.accepted &&
           evaluated.origin_station == (int)unit->origin_station;
}

static bool shipyard_pod_material_trusted(const world_t *w,
                                          int station_idx,
                                          const cargo_pod_t *pod,
                                          commodity_t material) {
    if (!w || !pod ||
        !cargo_pod_has_exact_manifest(pod, material) ||
        !cargo_pod_custody_charge_anchor_valid(pod) ||
        pod->custody_charge_total > 0) {
        return false;
    }
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        if (!shipyard_chainless_unit_trusted(
                w, station_idx, pod,
                &pod->manifest_units[i])) {
            return false;
        }
    }
    return !pod->has_shell_frame ||
           shipyard_chainless_unit_trusted(
               w, station_idx, pod, &pod->shell_frame);
}

static bool emit_shipyard_construction_contributions(
    world_t *w, station_t *station, int station_idx,
    int yard_idx, const cargo_unit_t *units, size_t unit_count,
    float progress_before, float cost) {
    if (!w || !station || !units || unit_count == 0 ||
        unit_count > CHAIN_LOG_BATCH_MAX_EVENTS ||
        yard_idx < 0 || yard_idx >= station->module_count ||
        cost <= 0.0f) {
        return false;
    }
    chain_payload_construction_t
        payloads[CHAIN_LOG_BATCH_MAX_EVENTS];
    chain_log_batch_event_t
        events[CHAIN_LOG_BATCH_MAX_EVENTS];
    memset(payloads, 0, sizeof(payloads));
    memset(events, 0, sizeof(events));
    for (size_t i = 0; i < unit_count; i++) {
        if (!cargo_unit_pub_nonzero(&units[i])) return false;
        chain_payload_construction_t *payload = &payloads[i];
        memcpy(payload->cargo_pub, units[i].pub,
               sizeof(payload->cargo_pub));
        payload->target_kind = CONSTRUCTION_TARGET_MODULE;
        payload->station_index = (uint8_t)station_idx;
        payload->module_index = (uint8_t)yard_idx;
        payload->module_type = (uint8_t)MODULE_SHIPYARD;
        payload->commodity = units[i].commodity;
        payload->target_id = 0u;
        payload->contributed_units = 1.0f;
        payload->progress_after =
            progress_before + (float)(i + 1u) / cost;
        if (payload->progress_after > 1.0f)
            payload->progress_after = 1.0f;
        events[i] = (chain_log_batch_event_t){
            .type = CHAIN_EVT_CONSTRUCTION,
            .payload = payload,
            .payload_len = (uint16_t)sizeof(*payload),
        };
    }
    chain_log_append_result_t appended =
        chain_log_emit_batch(w, station, events, unit_count);
    return appended.status == CHAIN_LOG_APPEND_OK &&
           appended.event_count == (uint16_t)unit_count;
}

static bool shipyard_material_pod_staged_at_hopper(
    const world_t *w, const station_t *st, int station_idx,
    const cargo_pod_t *pod, commodity_t material,
    int yard_idx, bool allow_player_tow);

static int shipyard_feed_nascent_from_loose_pods(world_t *w,
                                                 station_t *st,
                                                 int station_idx,
                                                 int yard_idx,
                                                 const scaffold_t *nascent,
                                                 commodity_t material,
                                                 int max_units) {
    if (!w || !st || !nascent || material >= COMMODITY_COUNT ||
        max_units <= 0) {
        return 0;
    }
    int accepted = 0;
    for (int i = 0; i < MAX_CARGO_PODS && accepted < max_units; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (cargo_pod_has_player_tractor(pod) ||
            !shipyard_pod_material_trusted(
                w, station_idx, pod, material) ||
            !shipyard_material_pod_staged_at_hopper(
                w, st, station_idx, pod, material,
                yard_idx, false)) {
            continue;
        }
        cargo_pod_t staged_pod = *pod;
        cargo_unit_t units[CHAIN_LOG_BATCH_MAX_EVENTS];
        size_t unit_count = 0;
        int room = max_units - accepted;
        if (room > CHAIN_LOG_BATCH_MAX_EVENTS)
            room = CHAIN_LOG_BATCH_MAX_EVENTS;
        while ((int)unit_count < room &&
               cargo_pod_has_exact_manifest(&staged_pod, material)) {
            cargo_unit_t unit = {0};
            if (!cargo_pod_take_manifest_unit(
                    &staged_pod, material, &unit)) {
                break;
            }
            units[unit_count++] = unit;
        }
        if (unit_count == 0) continue;
        if (!emit_shipyard_construction_contributions(
                w, st, station_idx, yard_idx,
                units, unit_count,
                nascent->build_amount + (float)accepted,
                module_build_cost(nascent->module_type))) {
            return accepted > 0 ? accepted : -1;
        }
        w->cargo_pods[i] = staged_pod;
        if (!staged_pod.active)
            world_cargo_pod_clear_tractor(w, i);
        accepted += (int)unit_count;
    }
    return accepted;
}

static bool shipyard_material_pod_staged_at_hopper(const world_t *w,
                                                   const station_t *st,
                                                   int station_idx,
                                                   const cargo_pod_t *pod,
                                                   commodity_t material,
                                                   int yard_idx,
                                                   bool allow_player_tow) {
    if (!w || !st || !pod || material >= COMMODITY_COUNT) return false;
    bool arrived_at_yard = yard_idx >= 0 &&
        yard_idx < st->module_count &&
        cargo_pod_is_tractored_by_module(
            pod, station_idx, yard_idx) &&
        cargo_pod_module_tractor_arrived(
            w, pod, station_idx, yard_idx);
    if (arrived_at_yard) return true;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *hopper = &st->modules[i];
        if (hopper->scaffold || hopper->type != MODULE_HOPPER) continue;
        if ((commodity_t)hopper->commodity != material) continue;
        if (cargo_pod_is_tractored_by_module(pod, station_idx, i)) {
            return cargo_pod_module_tractor_arrived(
                w, pod, station_idx, i);
        }
        if (allow_player_tow && cargo_pod_has_player_tractor(pod)) {
            vec2 hopper_pos = module_world_pos_ring(st, hopper->ring,
                                                    hopper->slot);
            if (v2_dist_sq(pod->pos, hopper_pos) <=
                HOPPER_INTAKE_STAGING_RANGE * HOPPER_INTAKE_STAGING_RANGE)
                return true;
        }
    }
    return false;
}

static int shipyard_ship_tow_slot_for_pod(const ship_t *ship, int pod_idx) {
    if (!ship || pod_idx < 0) return -1;
    for (int t = 0; t < ship->towed_pod_count && t < 10; t++) {
        if (ship->towed_pods[t] == pod_idx) return t;
    }
    return -1;
}

static int shipyard_staged_material_count(const world_t *w,
                                          const station_t *st,
                                          int station_idx,
                                          const ship_t *ship,
                                          commodity_t c,
                                          bool include_towed_pods,
                                          int yard_idx) {
    if (!w || !st || c >= COMMODITY_COUNT) return 0;
    int total = 0;
    for (int i = 0; i < MAX_CARGO_PODS; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!shipyard_pod_material_trusted(
                w, station_idx, pod, c)) continue;
        int tow_slot = shipyard_ship_tow_slot_for_pod(ship, i);
        bool allow_player_tow = cargo_pod_has_player_tractor(pod) &&
                                include_towed_pods &&
                                tow_slot >= 0;
        if (cargo_pod_has_player_tractor(pod) &&
            (!include_towed_pods ||
             tow_slot < 0)) {
            continue;
        }
        if (!shipyard_material_pod_staged_at_hopper(
                w, st, station_idx, pod, c,
                yard_idx, allow_player_tow))
            continue;
        total += (int)pod->manifest_count;
        if (c == COMMODITY_FRAME && pod->has_shell_frame)
            total++;
    }
    return total;
}

/* Is there a LOOSE scaffold still occupying the construction area near
 * this station's center? Used to gate spawning the next nascent. */
static bool construction_area_blocked(const world_t *w, int station_idx) {
    return station_construction_area_blocked(&w->stations[station_idx],
                                             w->scaffolds,
                                             MAX_SCAFFOLDS);
}

enum {
    SHIP_BIRTH_FERRITE = 0,
    SHIP_BIRTH_CUPRITE = 1,
    SHIP_BIRTH_CRYSTAL = 2,
    SHIP_BIRTH_FRAGMENT_COUNT =
        SHIP_BIRTH_PROOF_FRAGMENT_COUNT,
    SHIP_BIRTH_INGOTS_PER_FRAGMENT = 4,
    SHIP_BIRTH_FRAME_COUNT = 4,
};

typedef struct {
    bool valid;
    uint8_t soul_pub[32];
    uint8_t material_root[32];
    uint8_t fragment_pubs[SHIP_BIRTH_FRAGMENT_COUNT][32];
    uint8_t fragment_grades[SHIP_BIRTH_FRAGMENT_COUNT];
} ship_birth_material_t;

static float ship_birth_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool ship_birth_bytes_any(const uint8_t *bytes, size_t len) {
    if (!bytes) return false;
    for (size_t i = 0; i < len; i++)
        if (bytes[i] != 0) return true;
    return false;
}

static void ship_birth_hash_u32(sha256_ctx_t *ctx, uint32_t v) {
    uint8_t b[4] = {
        (uint8_t)(v & 0xffu),
        (uint8_t)((v >> 8) & 0xffu),
        (uint8_t)((v >> 16) & 0xffu),
        (uint8_t)((v >> 24) & 0xffu),
    };
    sha256_update(ctx, b, sizeof(b));
}

static bool ship_birth_domain_hash(const char *domain,
                                   const uint8_t pubs[][32],
                                   size_t count,
                                   uint8_t out[32]) {
    uint8_t root[32];
    sha256_ctx_t ctx;
    if (!domain || !out || !pubs || count == 0) return false;
    if (!hash_merkle_root(pubs, count, root)) return false;
    sha256_init(&ctx);
    sha256_update(&ctx, domain, strlen(domain));
    ship_birth_hash_u32(&ctx, (uint32_t)count);
    sha256_update(&ctx, root, sizeof(root));
    sha256_final(&ctx, out);
    return true;
}

bool ship_birth_proof_compute_v1(
    const void *fragment_pubs_3x32,
    const uint8_t fragment_grades[SHIP_BIRTH_PROOF_FRAGMENT_COUNT],
    uint8_t soul_pub_out[32],
    uint8_t material_root_out[32]) {
    const uint8_t *fragment_pub_bytes = fragment_pubs_3x32;
    cargo_unit_t ferrite[SHIP_BIRTH_INGOTS_PER_FRAGMENT];
    cargo_unit_t cuprite[SHIP_BIRTH_INGOTS_PER_FRAGMENT];
    cargo_unit_t crystal[SHIP_BIRTH_INGOTS_PER_FRAGMENT];
    cargo_unit_t frames[SHIP_BIRTH_FRAME_COUNT];
    cargo_unit_t laser = {0};
    cargo_unit_t tractor = {0};
    uint8_t soul_inputs[4][32];
    uint8_t final_inputs[9][32];
    int final_count = 0;
    const commodity_t refined[SHIP_BIRTH_FRAGMENT_COUNT] = {
        COMMODITY_FERRITE_INGOT,
        COMMODITY_CUPRITE_INGOT,
        COMMODITY_CRYSTAL_INGOT,
    };
    cargo_unit_t *ingots[SHIP_BIRTH_FRAGMENT_COUNT] = {
        ferrite, cuprite, crystal,
    };

    if (soul_pub_out) memset(soul_pub_out, 0, 32);
    if (material_root_out) memset(material_root_out, 0, 32);
    if (!fragment_pubs_3x32 || !fragment_grades ||
        !soul_pub_out || !material_root_out) {
        return false;
    }
    for (int f = 0; f < SHIP_BIRTH_FRAGMENT_COUNT; f++) {
        const uint8_t *fragment_pub =
            fragment_pub_bytes + (size_t)f * 32u;
        if (fragment_grades[f] >= MINING_GRADE_COUNT ||
            !ship_birth_bytes_any(fragment_pub, 32)) {
            return false;
        }
        for (int prior = 0; prior < f; prior++) {
            const uint8_t *prior_pub =
                fragment_pub_bytes + (size_t)prior * 32u;
            if (memcmp(prior_pub, fragment_pub, 32) == 0) {
                return false;
            }
        }
        for (int i = 0; i < SHIP_BIRTH_INGOTS_PER_FRAGMENT; i++) {
            if (!hash_ingot(
                    refined[f],
                    (mining_grade_t)fragment_grades[f],
                    fragment_pub, (uint16_t)i,
                    &ingots[f][i])) {
                return false;
            }
        }
    }

    for (int i = 0; i < SHIP_BIRTH_FRAME_COUNT; i++) {
        if (!hash_product(RECIPE_FRAME_BASIC, &ferrite[0], 1,
                          (uint16_t)i, &frames[i])) {
            return false;
        }
    }
    cargo_unit_t laser_inputs[2] = { crystal[0], frames[0] };
    if (!hash_product(RECIPE_LASER_BASIC, laser_inputs, 2, 0, &laser))
        return false;
    cargo_unit_t tractor_inputs[2] = { cuprite[0], frames[1] };
    if (!hash_product(
            RECIPE_TRACTOR_COIL, tractor_inputs, 2, 0, &tractor)) {
        return false;
    }

    memcpy(soul_inputs[0], crystal[2].pub, 32);
    memcpy(soul_inputs[1], crystal[3].pub, 32);
    memcpy(soul_inputs[2], cuprite[2].pub, 32);
    memcpy(soul_inputs[3], cuprite[3].pub, 32);
    if (!ship_birth_domain_hash(
            "SIGNAL-birth-star-v1",
            (const uint8_t (*)[32])soul_inputs, 4,
            soul_pub_out)) {
        return false;
    }

    memcpy(final_inputs[final_count++], ferrite[1].pub, 32);
    memcpy(final_inputs[final_count++], ferrite[2].pub, 32);
    memcpy(final_inputs[final_count++], ferrite[3].pub, 32);
    memcpy(final_inputs[final_count++], frames[2].pub, 32);
    memcpy(final_inputs[final_count++], frames[3].pub, 32);
    memcpy(final_inputs[final_count++], laser.pub, 32);
    memcpy(final_inputs[final_count++], tractor.pub, 32);
    memcpy(final_inputs[final_count++], crystal[1].pub, 32);
    memcpy(final_inputs[final_count++], cuprite[1].pub, 32);
    return ship_birth_domain_hash(
        "SIGNAL-birth-hull-v1",
        (const uint8_t (*)[32])final_inputs,
        (size_t)final_count, material_root_out);
}

static bool ship_birth_fragment_source_pub(const world_t *w, int slot,
                                           uint8_t out[32]) {
    if (out) memset(out, 0, 32);
    if (!w || !out || slot < 0 || slot >= MAX_ASTEROIDS) {
        return false;
    }
    const asteroid_t *a = &w->asteroids[slot];
    const fracture_claim_state_t *claim = &w->fracture_claims[slot];
    if (!a->active || !a->fracture_child ||
        a->tier != ASTEROID_TIER_S ||
        !asteroid_is_collectible(a) ||
        a->ore < (float)SHIP_BIRTH_INGOTS_PER_FRAGMENT ||
        a->grade >= (uint8_t)MINING_GRADE_COUNT ||
        !claim->resolved || claim->active ||
        claim->best_grade != a->grade ||
        !ship_birth_bytes_any(a->fragment_pub,
                              sizeof(a->fragment_pub))) {
        return false;
    }
    uint8_t expected[32];
    mining_fragment_pub_compute(
        a->fracture_seed, claim->best_player_pub,
        claim->best_nonce, expected);
    if (memcmp(expected, a->fragment_pub, sizeof(expected)) != 0) {
        return false;
    }
    memcpy(out, a->fragment_pub, 32);
    return true;
}

static bool ship_birth_ship_tows_fragment(const ship_t *ship, int idx) {
    if (!ship || idx < 0) return false;
    int cap = (int)(sizeof(ship->towed_fragments) /
                    sizeof(ship->towed_fragments[0]));
    int count = ship->towed_count;
    if (count < 0) count = 0;
    if (count > cap) count = cap;
    for (int t = 0; t < count; t++) {
        if (ship->towed_fragments[t] == idx) return true;
    }
    return false;
}

static bool ship_birth_fragment_claimed(
    const world_t *w,
    int idx,
    const ship_birth_assembly_t *ignore) {
    if (!w || idx < 0 || idx >= MAX_ASTEROIDS) return true;
    for (int station_idx = 0; station_idx < MAX_STATIONS; station_idx++) {
        for (int build_idx = 0; build_idx < 4; build_idx++) {
            const ship_birth_assembly_t *birth =
                &w->ship_birth_assemblies[station_idx][build_idx];
            if (!birth->active || birth == ignore) continue;
            for (int f = 0; f < SHIP_BIRTH_FRAGMENT_COUNT; f++) {
                if (birth->fragment_slots[f] == idx) return true;
            }
        }
    }
    return false;
}

static bool ship_birth_fragment_busy_except(
    const world_t *w,
    int idx,
    const ship_birth_assembly_t *ignore) {
    if (!w || idx < 0 || idx >= MAX_ASTEROIDS) return true;
    const asteroid_t *a = &w->asteroids[idx];
    if (!a->active) return true;
    if (ship_birth_fragment_claimed(w, idx, ignore)) return true;
    if (a->thrown_timer_q > 0 ||
        ship_birth_bytes_any(a->thrown_by_token, sizeof(a->thrown_by_token))) {
        return true;
    }
    const fracture_claim_state_t *claim = &w->fracture_claims[idx];
    if (claim->active && !claim->resolved) return true;
    for (int p = 0; p < MAX_PLAYERS; p++) {
        if (ship_birth_ship_tows_fragment(w->players[p].ship, idx))
            return true;
    }
    for (int n = 0; n < MAX_NPC_SHIPS; n++) {
        const npc_ship_t *npc = &w->npc_ships[n];
        if (!npc->active) continue;
        if (npc_towed_fragment_index(npc) == idx) return true;
        if (ship_birth_ship_tows_fragment(npc->ship, idx)) return true;
    }
    return false;
}

static bool ship_birth_fragment_busy(const world_t *w, int idx) {
    return ship_birth_fragment_busy_except(w, idx, NULL);
}

static int ship_birth_pick_fragment(world_t *w, int station_idx,
                                    commodity_t commodity,
                                    int avoid_a, int avoid_b) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return -1;
    const station_t *st = &w->stations[station_idx];
    if (!station_exists(st)) return -1;
    float range = st->signal_range > 0.0f ? st->signal_range : 9000.0f;
    float range_sq = range * range;
    int seen = 0;
    int pick = -1;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (i == avoid_a || i == avoid_b) continue;
        asteroid_t *a = &w->asteroids[i];
        if (!a->active || !asteroid_is_collectible(a)) continue;
        if (a->commodity != commodity) continue;
        uint8_t fragment_pub[32];
        if (!ship_birth_fragment_source_pub(
                w, i, fragment_pub)) {
            continue;
        }
        if (a->smelt_progress > 0.0001f) continue;
        if (v2_dist_sq(a->pos, st->pos) > range_sq) continue;
        if (ship_birth_fragment_busy(w, i)) continue;
        seen++;
        if (rand_int(&w->rng, 1, seen) == 1)
            pick = i;
    }
    return pick;
}

static int ship_birth_find_fragment_const(const world_t *w, int station_idx,
                                          commodity_t commodity,
                                          int avoid_a, int avoid_b) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS) return -1;
    const station_t *st = &w->stations[station_idx];
    if (!station_exists(st)) return -1;
    float range = st->signal_range > 0.0f ? st->signal_range : 9000.0f;
    float range_sq = range * range;
    for (int i = 0; i < MAX_ASTEROIDS; i++) {
        if (i == avoid_a || i == avoid_b) continue;
        const asteroid_t *a = &w->asteroids[i];
        if (!a->active || !asteroid_is_collectible(a)) continue;
        if (a->commodity != commodity) continue;
        uint8_t fragment_pub[32];
        if (!ship_birth_fragment_source_pub(
                w, i, fragment_pub)) {
            continue;
        }
        if (a->smelt_progress > 0.0001f) continue;
        if (v2_dist_sq(a->pos, st->pos) > range_sq) continue;
        if (ship_birth_fragment_busy(w, i)) continue;
        return i;
    }
    return -1;
}

static bool ship_birth_station_has_fragments(const world_t *w,
                                             int station_idx) {
    int fe = ship_birth_find_fragment_const(w, station_idx,
                                            COMMODITY_FERRITE_ORE, -1, -1);
    int cu = ship_birth_find_fragment_const(w, station_idx,
                                            COMMODITY_CUPRITE_ORE, fe, -1);
    int cr = ship_birth_find_fragment_const(w, station_idx,
                                            COMMODITY_CRYSTAL_ORE, fe, cu);
    return fe >= 0 && cu >= 0 && cr >= 0;
}

static bool ship_birth_assembly_start(world_t *w, int station_idx,
                                      int build_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        build_idx < 0 || build_idx >= 4) {
        return false;
    }
    ship_birth_assembly_t *birth =
        &w->ship_birth_assemblies[station_idx][build_idx];
    if (birth->active) return true;

    int fe = ship_birth_pick_fragment(w, station_idx, COMMODITY_FERRITE_ORE,
                                      -1, -1);
    int cu = ship_birth_pick_fragment(w, station_idx, COMMODITY_CUPRITE_ORE,
                                      fe, -1);
    int cr = ship_birth_pick_fragment(w, station_idx, COMMODITY_CRYSTAL_ORE,
                                      fe, cu);
    if (fe < 0 || cu < 0 || cr < 0) return false;

    memset(birth, 0, sizeof(*birth));
    birth->active = true;
    birth->fragment_slots[SHIP_BIRTH_FERRITE] = (int16_t)fe;
    birth->fragment_slots[SHIP_BIRTH_CUPRITE] = (int16_t)cu;
    birth->fragment_slots[SHIP_BIRTH_CRYSTAL] = (int16_t)cr;
    vec2 target = v2(0.0f, 0.0f);
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        int idx = birth->fragment_slots[i];
        asteroid_t *a = &w->asteroids[idx];
        target = v2_add(target, a->pos);
        if (!ship_birth_fragment_source_pub(
                w, idx, birth->fragment_pubs[i])) {
            memset(birth, 0, sizeof(*birth));
            return false;
        }
        a->smelt_progress = 0.0f;
        a->net_dirty = true;
    }
    birth->target = v2_scale(target, 1.0f / (float)SHIP_BIRTH_FRAGMENT_COUNT);
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        int idx = birth->fragment_slots[i];
        birth->start_dist[i] =
            fixp_sqrtf(v2_dist_sq(w->asteroids[idx].pos, birth->target));
        if (birth->start_dist[i] < 1.0f) birth->start_dist[i] = 1.0f;
    }
    SIM_LOG("[ship-birth] station %d claimed fragments fe=%d cu=%d cr=%d\n",
            station_idx, fe, cu, cr);
    return true;
}

static bool ship_birth_assembly_still_valid(const world_t *w,
                                            const ship_birth_assembly_t *birth) {
    if (!w || !birth || !birth->active) return false;
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        int idx = birth->fragment_slots[i];
        if (idx < 0 || idx >= MAX_ASTEROIDS) return false;
        const asteroid_t *a = &w->asteroids[idx];
        if (!a->active || !asteroid_is_collectible(a)) return false;
        uint8_t source_pub[32];
        if (!ship_birth_fragment_source_pub(w, idx, source_pub) ||
            memcmp(source_pub, birth->fragment_pubs[i], 32) != 0) {
            return false;
        }
        if (ship_birth_fragment_busy_except(w, idx, birth)) return false;
    }
    return true;
}

static bool ship_birth_saved_geometry_valid(
    const ship_birth_assembly_t *birth) {
    if (!birth || !birth->active ||
        !isfinite(birth->target.x) ||
        !isfinite(birth->target.y) ||
        fabsf(birth->target.x) > WORLD_RADIUS * 2.0f ||
        fabsf(birth->target.y) > WORLD_RADIUS * 2.0f) {
        return false;
    }
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        if (!isfinite(birth->start_dist[i]) ||
            birth->start_dist[i] < 1.0f ||
            birth->start_dist[i] > WORLD_RADIUS * 4.0f ||
            !ship_birth_bytes_any(
                birth->fragment_pubs[i],
                sizeof(birth->fragment_pubs[i]))) {
            return false;
        }
        for (int prior = 0; prior < i; prior++) {
            if (memcmp(birth->fragment_pubs[prior],
                       birth->fragment_pubs[i], 32) == 0) {
                return false;
            }
        }
    }
    return true;
}

static bool ship_birth_plan_saved_assemblies(
    const world_t *w,
    int16_t staged_slots[MAX_STATIONS][4][SHIP_BIRTH_FRAGMENT_COUNT]) {
    if (!w || !staged_slots) return false;
    bool claimed[MAX_ASTEROIDS] = {false};
    memset(staged_slots, 0xff,
           sizeof(int16_t[MAX_STATIONS][4][SHIP_BIRTH_FRAGMENT_COUNT]));

    static const commodity_t expected[SHIP_BIRTH_FRAGMENT_COUNT] = {
        COMMODITY_FERRITE_ORE,
        COMMODITY_CUPRITE_ORE,
        COMMODITY_CRYSTAL_ORE,
    };

    for (int station_idx = 0; station_idx < MAX_STATIONS; station_idx++) {
        const station_t *station = &w->stations[station_idx];
        int build_count = station->pending_ship_build_count;
        if (build_count < 0 || build_count > 4) return false;
        for (int build_idx = 0; build_idx < 4; build_idx++) {
            const pending_ship_build_t *build =
                &station->pending_ship_builds[build_idx];
            const ship_birth_assembly_t *birth =
                &w->ship_birth_assemblies[station_idx][build_idx];
            bool expects_birth =
                build_idx < build_count &&
                build->mode ==
                    PENDING_SHIP_BUILD_MODE_BIRTH_ASSEMBLY;
            if (birth->active && !expects_birth) return false;
            if (expects_birth && !birth->active) {
                if (build->build_progress != 0.0f) return false;
                continue;
            }
            if (!birth->active) continue;
            if (!ship_birth_saved_geometry_valid(birth)) return false;

            for (int f = 0; f < SHIP_BIRTH_FRAGMENT_COUNT; f++) {
                int matched = -1;
                for (int slot = 0; slot < MAX_ASTEROIDS; slot++) {
                    const asteroid_t *asteroid = &w->asteroids[slot];
                    if (!asteroid->active ||
                        !asteroid->fracture_child ||
                        !asteroid_is_collectible(asteroid) ||
                        asteroid->commodity != expected[f]) {
                        continue;
                    }
                    uint8_t source_pub[32];
                    if (!ship_birth_fragment_source_pub(
                            w, slot, source_pub)) {
                        continue;
                    }
                    if (memcmp(source_pub, birth->fragment_pubs[f], 32) != 0)
                        continue;
                    if (matched >= 0) return false;
                    matched = slot;
                }
                if (matched < 0 || claimed[matched] ||
                    ship_birth_fragment_busy_except(w, matched, birth)) {
                    return false;
                }
                claimed[matched] = true;
                staged_slots[station_idx][build_idx][f] =
                    (int16_t)matched;
            }
        }
    }
    return true;
}

bool world_ship_birth_saved_assemblies_valid(const world_t *w) {
    int16_t staged_slots[MAX_STATIONS][4][SHIP_BIRTH_FRAGMENT_COUNT];
    if (!ship_birth_plan_saved_assemblies(w, staged_slots)) return false;
    for (int station_idx = 0; station_idx < MAX_STATIONS; station_idx++) {
        for (int build_idx = 0; build_idx < 4; build_idx++) {
            const ship_birth_assembly_t *birth =
                &w->ship_birth_assemblies[station_idx][build_idx];
            if (!birth->active) continue;
            if (memcmp(birth->fragment_slots,
                       staged_slots[station_idx][build_idx],
                       sizeof(birth->fragment_slots)) != 0) {
                return false;
            }
        }
    }
    return true;
}

bool world_ship_birth_rebind_saved_assemblies(world_t *w) {
    if (!w) return false;
    int16_t staged_slots[MAX_STATIONS][4][SHIP_BIRTH_FRAGMENT_COUNT];
    if (!ship_birth_plan_saved_assemblies(w, staged_slots)) return false;

    for (int station_idx = 0; station_idx < MAX_STATIONS; station_idx++) {
        for (int build_idx = 0; build_idx < 4; build_idx++) {
            ship_birth_assembly_t *birth =
                &w->ship_birth_assemblies[station_idx][build_idx];
            if (!birth->active) continue;
            memcpy(birth->fragment_slots,
                   staged_slots[station_idx][build_idx],
                   sizeof(birth->fragment_slots));
        }
    }
    return true;
}

static bool ship_birth_material_from_fragments(
    const world_t *w, const ship_birth_assembly_t *birth, int station_idx,
    ship_birth_material_t *out) {
    if (!w || !birth || !out) return false;
    (void)station_idx;
    memset(out, 0, sizeof(*out));
    memcpy(out->fragment_pubs, birth->fragment_pubs,
           sizeof(out->fragment_pubs));
    for (int f = 0; f < SHIP_BIRTH_FRAGMENT_COUNT; f++) {
        int slot = birth->fragment_slots[f];
        if (slot < 0 || slot >= MAX_ASTEROIDS ||
            w->asteroids[slot].grade >= MINING_GRADE_COUNT) {
            return false;
        }
        out->fragment_grades[f] = w->asteroids[slot].grade;
    }
    if (!ship_birth_proof_compute_v1(
            out->fragment_pubs, out->fragment_grades,
            out->soul_pub, out->material_root)) {
        return false;
    }
    out->valid = true;
    return true;
}

static bool ship_birth_assembly_step(world_t *w, int station_idx,
                                     int build_idx, float dt,
                                     ship_birth_material_t *out_material) {
    station_t *st = &w->stations[station_idx];
    pending_ship_build_t *build = &st->pending_ship_builds[build_idx];
    ship_birth_assembly_t *birth =
        &w->ship_birth_assemblies[station_idx][build_idx];
    if (!ship_birth_assembly_still_valid(w, birth)) {
        memset(birth, 0, sizeof(*birth));
        build->build_progress = 0.0f;
        return false;
    }

    birth->age += dt;
    int arrived = 0;
    float progress = 1.0f;
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        int idx = birth->fragment_slots[i];
        asteroid_t *a = &w->asteroids[idx];
        vec2 to_target = v2_sub(birth->target, a->pos);
        float dist = v2_len(to_target);
        float arrive = fmaxf(96.0f, a->radius + 14.0f);
        float ratio = 1.0f - ship_birth_clampf(dist / birth->start_dist[i],
                                               0.0f, 1.0f);
        if (ratio < progress) progress = ratio;
        if (dist <= arrive) {
            a->pos = birth->target;
            a->vel = v2(0.0f, 0.0f);
            a->net_dirty = true;
            arrived++;
            continue;
        }
        vec2 dir = v2_scale(to_target, 1.0f / fmaxf(dist, 0.001f));
        float speed = ship_birth_clampf(120.0f + dist * 0.9f,
                                        180.0f, 1100.0f);
        float step = fminf(dist, speed * dt);
        a->pos = v2_add(a->pos, v2_scale(dir, step));
        a->vel = v2_scale(dir, speed);
        a->spin *= 0.985f;
        a->smelt_progress = ship_birth_clampf(ratio, 0.0f, 0.98f);
        a->net_dirty = true;
    }
    build->build_progress = ship_birth_clampf(progress, build->build_progress,
                                              0.99f);
    if (arrived < SHIP_BIRTH_FRAGMENT_COUNT) return false;
    build->build_progress = 1.0f;
    return ship_birth_material_from_fragments(w, birth, station_idx,
                                              out_material);
}

static void ship_birth_apply_material(ship_asset_t *asset,
                                      const ship_birth_material_t *material) {
    if (!asset || !material || !material->valid) return;
    asset->birth_proof_version = SHIP_BIRTH_PROOF_VERSION_V1;
    memcpy(asset->birth_fragment_grades,
           material->fragment_grades,
           sizeof(asset->birth_fragment_grades));
    memcpy(asset->birth_soul_pub, material->soul_pub,
           sizeof(asset->birth_soul_pub));
    memcpy(asset->birth_material_root, material->material_root,
           sizeof(asset->birth_material_root));
    memcpy(asset->birth_fragment_pubs, material->fragment_pubs,
           sizeof(asset->birth_fragment_pubs));
}

static bool ship_birth_assembly_consume(world_t *w, int station_idx,
                                        int build_idx) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        build_idx < 0 || build_idx >= 4) {
        return false;
    }
    ship_birth_assembly_t *birth =
        &w->ship_birth_assemblies[station_idx][build_idx];
    if (!ship_birth_assembly_still_valid(w, birth)) return false;
    int slots[SHIP_BIRTH_FRAGMENT_COUNT];
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        slots[i] = birth->fragment_slots[i];
        for (int prior = 0; prior < i; prior++)
            if (slots[prior] == slots[i]) return false;
    }
    /* All fallible identity checks are complete before the first clear. */
    for (int i = 0; i < SHIP_BIRTH_FRAGMENT_COUNT; i++) {
        clear_asteroid(&w->asteroids[slots[i]]);
        fracture_claim_state_reset(&w->fracture_claims[slots[i]]);
    }
    memset(birth, 0, sizeof(*birth));
    return true;
}

bool shipyard_hull_bill(hull_class_t hull_class, shipyard_bill_t *out_bill) {
    if (!out_bill || (unsigned)hull_class >= HULL_CLASS_COUNT) return false;
    cell_graph_t graph = {0};
    if (!cell_graph_authored(ship_cell_layout_kind(hull_class), &graph))
        return false;
    cell_matter_cost_t matter = cell_graph_matter_cost(&graph);
    memset(out_bill, 0, sizeof(*out_bill));
    out_bill->units[COMMODITY_FRAME] = matter.struts;
    out_bill->units[COMMODITY_ENGINE_MODULE] =
        cell_graph_role_count(&graph, CELL_ROLE_ENGINE);
    out_bill->units[COMMODITY_LASER_MODULE] =
        cell_graph_role_count(&graph, CELL_ROLE_WEAPON);
    out_bill->units[COMMODITY_TRACTOR_MODULE] =
        cell_graph_role_count(&graph, CELL_ROLE_TOW);
    return true;
}

bool shipyard_bill_for_ship(const ship_t *ship, hull_class_t target,
                            shipyard_bill_t *out) {
    if (!shipyard_hull_bill(target, out)) return false;
    if (ship && ship->hull_class == HULL_CLASS_TRIANGLE && target == HULL_CLASS_MINER) {
        /* Reuse the pilot's drive, cutter and line. Press the frame in place. */
        int struts = out->units[COMMODITY_FRAME];
        *out = (shipyard_bill_t){0};
        out->units[COMMODITY_FERRITE_INGOT] =
            (struts + CELL_STRUTS_PER_INGOT - 1) / CELL_STRUTS_PER_INGOT;
    }
    return true;
}

bool shipyard_hull_cost(hull_class_t hull_class, int *out_frames,
                        int *out_lasers, int *out_tractors) {
    shipyard_bill_t bill = {0};
    if (!shipyard_hull_bill(hull_class, &bill)) return false;
    if (out_frames) *out_frames = bill.units[COMMODITY_FRAME];
    if (out_lasers) *out_lasers = bill.units[COMMODITY_LASER_MODULE];
    if (out_tractors) *out_tractors = bill.units[COMMODITY_TRACTOR_MODULE];
    return true;
}

bool shipyard_can_commission_hull(const station_t *st, hull_class_t hull_class) {
    if (!st || station_active_shipyard_count(st) < 1) return false;
    shipyard_bill_t bill = {0};
    if (!shipyard_hull_bill(hull_class, &bill)) return false;
    for (int c = 0; c < COMMODITY_COUNT; c++) {
        if (station_finished_count(st, (commodity_t)c) < bill.units[c])
            return false;
    }
    return true;
}

static int shipyard_station_material_available(const station_t *st,
                                               commodity_t c,
                                               int yard_idx) {
    if (!st || c >= COMMODITY_COUNT) return 0;
    (void)yard_idx;
    int stored = station_finished_count(st, c);
    if (stored <= 0) return 0;
    for (int i = 0; i < st->module_count; i++) {
        const station_module_t *hopper = &st->modules[i];
        if (hopper->scaffold || hopper->type != MODULE_HOPPER) continue;
        if ((commodity_t)hopper->commodity != c) continue;
        return stored;
    }
    return 0;
}

static int shipyard_material_available(const station_t *st, const world_t *w,
                                       int station_idx, const ship_t *ship,
                                       commodity_t c,
                                       bool include_towed_pods,
                                       int yard_idx) {
    int total = shipyard_station_material_available(st, c, yard_idx);
    total += shipyard_staged_material_count(w, st, station_idx, ship, c,
                                            include_towed_pods, yard_idx);
    return total;
}

static bool shipyard_can_commission_hull_at_yard(const world_t *w,
                                                 const station_t *st,
                                                 int station_idx,
                                                 const ship_t *ship,
                                                 hull_class_t hull_class,
                                                 bool include_towed_pods,
                                                 int yard_idx) {
    if (!w || !st || yard_idx < 0 || yard_idx >= st->module_count)
        return false;
    const station_module_t *yard = &st->modules[yard_idx];
    if (yard->scaffold || yard->type != MODULE_SHIPYARD) return false;
    shipyard_bill_t bill = {0};
    if (!shipyard_bill_for_ship(ship, hull_class, &bill)) return false;
    for (int c = 0; c < COMMODITY_COUNT; c++) {
        if (bill.units[c] <= 0) continue;
        if (shipyard_material_available(
                st, w, station_idx, ship, (commodity_t)c,
                include_towed_pods, yard_idx) < bill.units[c]) {
            return false;
        }
    }
    return true;
}

static bool shipyard_find_ready_yard_for_hull(const world_t *w,
                                              const station_t *st,
                                              int station_idx,
                                              const ship_t *ship,
                                              hull_class_t hull_class,
                                              bool include_towed_pods,
                                              int *out_yard_idx) {
    if (out_yard_idx) *out_yard_idx = -1;
    if (!w || !st || station_active_shipyard_count(st) < 1) return false;
    for (int i = 0; i < st->module_count; i++) {
        if (shipyard_can_commission_hull_at_yard(
                w, st, station_idx, ship, hull_class, include_towed_pods, i)) {
            if (out_yard_idx) *out_yard_idx = i;
            return true;
        }
    }
    return false;
}

static bool shipyard_can_commission_hull_from_ship(const world_t *w,
                                                   const station_t *st,
                                                   int station_idx,
                                                   const ship_t *ship,
                                                   hull_class_t hull_class,
                                                   bool include_towed_pods) {
    return shipyard_find_ready_yard_for_hull(w, st, station_idx, ship, hull_class,
                                             include_towed_pods, NULL);
}

static bool shipyard_prepare_pending_ship_build(
    pending_ship_build_t *build,
    const actor_principal_t *owner_principal,
    hull_class_t hull_class) {
    if (!build ||
        !actor_principal_is_canonical(owner_principal) ||
        (owner_principal->kind != ACTOR_PRINCIPAL_PLAYER &&
         owner_principal->kind != ACTOR_PRINCIPAL_STATION)) {
        return false;
    }
    memset(build, 0, sizeof(*build));
    build->hull_class = hull_class;
    build->owner_principal = *owner_principal;
    build->build_progress = 0.0f;
    build->mode = (uint8_t)PENDING_SHIP_BUILD_MODE_UNKNOWN;
    return true;
}

typedef struct {
    int pod_idx;
    cargo_pod_t pod;
} shipyard_staged_pod_t;

typedef struct {
    cargo_store_t station_store;
    shipyard_staged_pod_t pods[CHAIN_LOG_BATCH_MAX_EVENTS];
    size_t pod_count;
    cargo_unit_t units[CHAIN_LOG_BATCH_MAX_EVENTS];
    size_t unit_count;
} shipyard_material_plan_t;

static void shipyard_material_plan_cleanup(shipyard_material_plan_t *plan) {
    if (!plan) return;
    cargo_store_cleanup(&plan->station_store);
    memset(plan, 0, sizeof(*plan));
}

static cargo_pod_t *shipyard_material_plan_stage_pod(
    shipyard_material_plan_t *plan, const world_t *w, int pod_idx) {
    if (!plan || !w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS)
        return NULL;
    for (size_t i = 0; i < plan->pod_count; i++) {
        if (plan->pods[i].pod_idx == pod_idx)
            return &plan->pods[i].pod;
    }
    if (plan->pod_count >= CHAIN_LOG_BATCH_MAX_EVENTS)
        return NULL;
    shipyard_staged_pod_t *staged =
        &plan->pods[plan->pod_count++];
    staged->pod_idx = pod_idx;
    staged->pod = w->cargo_pods[pod_idx];
    return &staged->pod;
}

static const cargo_receipt_chain_t *shipyard_store_chain_at(
    const cargo_store_t *store, uint16_t index) {
    const ship_receipts_t *receipts =
        cargo_store_receipts_const(store);
    if (!receipts || !receipts->chains || index >= receipts->count)
        return NULL;
    return &receipts->chains[index];
}

static bool shipyard_stage_one_material(
    world_t *w, const station_t *st, int station_idx,
    const ship_t *ship, commodity_t material, int needed,
    bool include_towed_pods, int yard_idx,
    shipyard_material_plan_t *plan) {
    if (!w || !st || !plan || material >= COMMODITY_COUNT || needed < 0)
        return false;
    int remaining = needed;

    for (int i = 0; i < MAX_CARGO_PODS && remaining > 0; i++) {
        const cargo_pod_t *pod = &w->cargo_pods[i];
        if (!shipyard_pod_material_trusted(
                w, station_idx, pod, material)) {
            continue;
        }
        int tow_slot = shipyard_ship_tow_slot_for_pod(ship, i);
        bool allow_player_tow = cargo_pod_has_player_tractor(pod) &&
                                include_towed_pods && tow_slot >= 0;
        if (cargo_pod_has_player_tractor(pod) && !allow_player_tow)
            continue;
        if (!shipyard_material_pod_staged_at_hopper(
                w, st, station_idx, pod, material,
                yard_idx, allow_player_tow)) {
            continue;
        }

        cargo_pod_t *staged =
            shipyard_material_plan_stage_pod(plan, w, i);
        if (!staged) return false;
        while (remaining > 0 &&
               cargo_pod_has_exact_manifest(staged, material)) {
            if (plan->unit_count >= CHAIN_LOG_BATCH_MAX_EVENTS)
                return false;
            cargo_unit_t removed = {0};
            if (!cargo_pod_take_manifest_unit(
                    staged, material, &removed)) {
                return false;
            }
            plan->units[plan->unit_count++] = removed;
            remaining--;
        }
    }

    while (remaining > 0) {
        int selected = -1;
        for (uint16_t i = 0;
             i < plan->station_store.manifest.count; i++) {
            const cargo_unit_t *unit =
                &plan->station_store.manifest.units[i];
            if ((commodity_t)unit->commodity != material)
                continue;
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, station_idx, unit,
                    shipyard_store_chain_at(
                        &plan->station_store, i));
            if (!evaluated.accepted) continue;
            selected = (int)i;
            break;
        }
        if (selected < 0 ||
            plan->unit_count >= CHAIN_LOG_BATCH_MAX_EVENTS) {
            return false;
        }
        cargo_unit_t removed = {0};
        cargo_receipt_chain_t removed_chain = {0};
        if (!cargo_store_remove_with_chain(
                &plan->station_store, (uint16_t)selected,
                &removed, &removed_chain)) {
            return false;
        }
        plan->units[plan->unit_count++] = removed;
        remaining--;
    }
    return true;
}

static bool shipyard_consume_hull_materials_atomic(
    world_t *w, station_t *st, int station_idx, ship_t *ship,
    const shipyard_bill_t *bill,
    bool include_towed_pods, int yard_idx) {
    if (!w || !st || !bill) {
        return false;
    }
    int total_units = 0;
    for (int c = 0; c < COMMODITY_COUNT; c++) {
        if (bill->units[c] < 0) return false;
        total_units += bill->units[c];
    }
    if (total_units <= 0 || total_units > CHAIN_LOG_BATCH_MAX_EVENTS)
        return false;

    shipyard_material_plan_t *plan =
        calloc(1, sizeof(*plan));
    if (!plan) return false;
    if (!cargo_store_clone(&plan->station_store, &st->cargo_store)) {
        free(plan);
        return false;
    }
    bool staged = true;
    for (int c = 0; c < COMMODITY_COUNT && staged; c++) {
        if (bill->units[c] <= 0) continue;
        staged = shipyard_stage_one_material(
            w, st, station_idx, ship, (commodity_t)c,
            bill->units[c], include_towed_pods, yard_idx, plan);
    }
    if (!staged || plan->unit_count != (size_t)total_units ||
        !emit_shipyard_construction_contributions(
            w, st, station_idx, yard_idx,
            plan->units, plan->unit_count, 0.0f,
            (float)plan->unit_count)) {
        shipyard_material_plan_cleanup(plan);
        free(plan);
        return false;
    }

    cargo_store_cleanup(&st->cargo_store);
    st->cargo_store = plan->station_store;
    memset(&plan->station_store, 0,
           sizeof(plan->station_store));
    st->manifest_dirty = true;
    for (size_t i = 0; i < plan->pod_count; i++) {
        int pod_idx = plan->pods[i].pod_idx;
        w->cargo_pods[pod_idx] = plan->pods[i].pod;
        if (!w->cargo_pods[pod_idx].active)
            world_cargo_pod_clear_tractor(w, pod_idx);
    }
    for (int c = 0; c < COMMODITY_COUNT; c++)
        if (bill->units[c] > 0)
            station_finished_sync(st, (commodity_t)c);
    shipyard_material_plan_cleanup(plan);
    free(plan);
    return true;
}

static bool shipyard_queue_hull_build(
    world_t *w,
    int station_idx,
    const actor_principal_t *owner_principal,
    int player_slot,
    hull_class_t hull_class,
    bool debit_player) {
    if (!w || station_idx < 0 || station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx]) ||
        (unsigned)hull_class >= HULL_CLASS_COUNT ||
        !actor_principal_is_canonical(owner_principal)) {
        return false;
    }
    station_t *st = &w->stations[station_idx];
    if (st->pending_ship_build_count >= 4) return false;

    server_player_t *sp = NULL;
    bool include_towed_pods = false;
    if (debit_player) {
        if (player_slot < 0 || player_slot >= MAX_PLAYERS ||
            owner_principal->kind != ACTOR_PRINCIPAL_PLAYER) {
            return false;
        }
        sp = &w->players[player_slot];
        actor_principal_t verified = actor_principal_none();
        actor_resolution_result_t resolved =
            world_resolve_player_principal(w, owner_principal);
        if (!server_player_is_gameplay_ready(sp) ||
            !sp->docked || !sp->ship ||
            !ship_hull_can_upgrade(sp->ship->hull_class, hull_class) ||
            sp->current_station != station_idx ||
            !actor_principal_from_verified_player(sp, &verified) ||
            !actor_principal_equal(&verified, owner_principal) ||
            resolved.state != ACTOR_RESOLUTION_ONLINE ||
            resolved.slot != player_slot) {
            return false;
        }
        include_towed_pods = true;
    } else {
        actor_resolution_result_t resolved =
            world_resolve_station_principal(w, owner_principal);
        if (player_slot != -1 ||
            owner_principal->kind != ACTOR_PRINCIPAL_STATION ||
            resolved.state != ACTOR_RESOLUTION_ONLINE) {
            return false;
        }
    }

    ship_t *material_ship = NULL;
    if (include_towed_pods) {
        if (!sp || !sp->ship) return false;
        material_ship = sp->ship;
    }

    ship_asset_t *pilot = NULL;
    if (material_ship && material_ship->hull_class == HULL_CLASS_TRIANGLE) {
        pilot = world_ship_asset_by_id(w, sp->ship_asset_id);
        if (!pilot || !player_has_assigned_ship_asset(w, sp) || pilot->ship != material_ship ||
            !actor_principal_equal(&pilot->owner_principal, owner_principal) ||
            pilot->hull_class != HULL_CLASS_TRIANGLE || hull_class != HULL_CLASS_MINER)
            return false;
    }
    int yard_idx = -1;
    bool use_birth_assembly = false;
    if (!shipyard_find_ready_yard_for_hull(
            w, st, station_idx, material_ship,
            hull_class, include_towed_pods, &yard_idx)) {
        if (pilot || (debit_player && ship_hull_grade(hull_class) > 1) ||
            station_active_shipyard_count(st) < 1 ||
            !ship_birth_station_has_fragments(w, station_idx)) {
            return false;
        }
        use_birth_assembly = true;
    }
    pending_ship_build_t build;
    if (!shipyard_prepare_pending_ship_build(
            &build, owner_principal, hull_class)) {
        return false;
    }
    build.mode = use_birth_assembly
        ? (uint8_t)PENDING_SHIP_BUILD_MODE_BIRTH_ASSEMBLY
        : (uint8_t)PENDING_SHIP_BUILD_MODE_MATERIAL;

    shipyard_bill_t bill = {0};
    if (!shipyard_bill_for_ship(material_ship, hull_class, &bill)) return false;
    /* Quote against the same trusted, pre-consumption material state used by
     * the readiness check. Consuming first changes the stock curve and would
     * let the transaction charge a price the player never saw. */
    float commission_cost = 0.0f;
    if (!use_birth_assembly) {
        for (int c = 0; c < COMMODITY_COUNT; c++)
            commission_cost += (float)bill.units[c] *
                station_sell_price(st, (commodity_t)c);
    }
    if (!use_birth_assembly &&
        !shipyard_consume_hull_materials_atomic(
            w, st, station_idx,
            material_ship,
            &bill,
            include_towed_pods, yard_idx)) {
        return false;
    }

    if (debit_player && sp) {
        if (server_player_is_gameplay_ready(sp) && sp->docked &&
            sp->current_station == station_idx)
            player_ledger_force_debit_at(sp, st, commission_cost);
    }

    if (pilot) {
        float condition = material_ship->hull / ship_max_hull(material_ship);
        pilot->hull_class = material_ship->hull_class = hull_class;
        material_ship->hull = clampf(condition, 0.0f, 1.0f) * ship_max_hull(material_ship);
        return true;
    }

    int idx = st->pending_ship_build_count++;
    st->pending_ship_builds[idx] = build;
    if (use_birth_assembly &&
        !ship_birth_assembly_start(w, station_idx, idx)) {
        st->pending_ship_build_count--;
        memset(&st->pending_ship_builds[idx], 0,
               sizeof(st->pending_ship_builds[idx]));
        memset(&w->ship_birth_assemblies[station_idx][idx], 0,
               sizeof(w->ship_birth_assemblies[station_idx][idx]));
        return false;
    }
    return true;
}

bool shipyard_queue_ship_commission(world_t *w, int station_idx, int owner,
                                    hull_class_t hull_class) {
    if (!w || owner < 0 || owner >= MAX_PLAYERS) return false;
    actor_principal_t owner_principal = actor_principal_none();
    if (!actor_principal_from_verified_player(
            &w->players[owner], &owner_principal)) {
        return false;
    }
    return shipyard_queue_hull_build(
        w, station_idx, &owner_principal, owner, hull_class, true);
}

bool shipyard_queue_station_hull_request(world_t *w, int requester_station,
                                         hull_class_t hull_class) {
    if (!w || requester_station < 0 || requester_station >= MAX_STATIONS)
        return false;
    if (!station_exists(&w->stations[requester_station])) return false;
    actor_principal_t requester = actor_principal_none();
    if (!actor_principal_from_station(
            w, requester_station, &requester)) {
        return false;
    }

    for (int s = 0; s < MAX_STATIONS; s++) {
        const station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        for (int p = 0; p < st->pending_ship_build_count; p++) {
            if (actor_principal_equal(
                    &st->pending_ship_builds[p].owner_principal,
                    &requester) &&
                st->pending_ship_builds[p].hull_class == hull_class) {
                return true;
            }
        }
    }

    int best_station = -1;
    float best_d = 1e18f;
    vec2 requester_pos = w->stations[requester_station].pos;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;
        if (st->pending_ship_build_count >= 4) continue;
        bool can_material = shipyard_can_commission_hull_from_ship(
            w, st, s, NULL, hull_class, false);
        bool can_birth = !can_material && station_active_shipyard_count(st) >= 1 &&
                         ship_birth_station_has_fragments(w, s);
        if (!can_material && !can_birth) continue;
        float d = (s == requester_station)
            ? -1.0f
            : v2_dist_sq(requester_pos, st->pos);
        if (d < best_d) {
            best_d = d;
            best_station = s;
        }
    }
    if (best_station < 0) return false;
    return shipyard_queue_hull_build(
        w, best_station, &requester, -1, hull_class, false);
}

static float shipyard_hull_build_time(hull_class_t hull_class) {
    const hull_def_t *def = hull_def_for_class(hull_class);
    return 10.0f + 5.0f * (float)def->module_slots;
}

static bool pending_ship_build_is_actionable(
    const pending_ship_build_t *build) {
    if (!build ||
        build->owner_quarantine_record_id != 0 ||
        build->mode_quarantine_record_id != 0 ||
        !actor_principal_is_canonical(&build->owner_principal) ||
        (build->owner_principal.kind != ACTOR_PRINCIPAL_PLAYER &&
         build->owner_principal.kind != ACTOR_PRINCIPAL_STATION)) {
        return false;
    }
    return build->mode == PENDING_SHIP_BUILD_MODE_MATERIAL ||
           build->mode == PENDING_SHIP_BUILD_MODE_BIRTH_ASSEMBLY;
}

static void step_shipyard_shipbuilding(world_t *w, float dt) {
    if (!w) return;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        if (station_active_shipyard_count(st) < 1) continue;
        if (st->pending_ship_build_count <= 0) continue;

        int build_idx = -1;
        int build_count = st->pending_ship_build_count;
        if (build_count > 4) build_count = 4;
        for (int i = 0; i < build_count; i++) {
            if (pending_ship_build_is_actionable(
                    &st->pending_ship_builds[i])) {
                build_idx = i;
                break;
            }
        }
        if (build_idx < 0) continue;

        pending_ship_build_t *pending =
            &st->pending_ship_builds[build_idx];
        ship_birth_material_t birth_material = {0};
        ship_asset_provenance_t provenance = SHIP_ASSET_PROVENANCE_SHIPYARD;
        bool birth_mode =
            pending->mode == PENDING_SHIP_BUILD_MODE_BIRTH_ASSEMBLY;
        if (birth_mode) {
            /*
             * Mode is durable; a missing/invalid sidecar must never turn a
             * no-material birth order into a free ordinary build.
             */
            if (!w->ship_birth_assemblies[s][build_idx].active) {
                pending->build_progress = 0.0f;
                (void)ship_birth_assembly_start(
                    w, s, build_idx);
                continue;
            }
            if (!ship_birth_assembly_step(
                    w, s, build_idx, dt, &birth_material)) {
                continue;
            }
            provenance = SHIP_ASSET_PROVENANCE_BIRTH_ASSEMBLY;
        } else {
            pending->build_progress +=
                dt / shipyard_hull_build_time(pending->hull_class);
            if (pending->build_progress < 1.0f) continue;
        }

        pending_ship_build_t build = *pending;
        hull_class_t hull_class = build.hull_class;
        ship_asset_t *completed_asset = NULL;
        int player_assign_slot = -1;
        if (build.owner_principal.kind == ACTOR_PRINCIPAL_PLAYER) {
            completed_asset = world_ship_asset_mint(
                w, hull_class, &build.owner_principal, s,
                provenance, false, s);
            actor_resolution_result_t resolved =
                world_resolve_player_principal(
                    w, &build.owner_principal);
            if (completed_asset &&
                resolved.state == ACTOR_RESOLUTION_ONLINE &&
                resolved.slot >= 0 &&
                resolved.slot < MAX_PLAYERS) {
                server_player_t *sp = &w->players[resolved.slot];
                if (server_player_is_gameplay_ready(sp) &&
                    sp->docked &&
                    sp->current_station == s &&
                    ship_asset_player_matches_owner(
                        w, completed_asset, sp)) {
                    player_assign_slot = resolved.slot;
                }
            }
        } else if (
            build.owner_principal.kind == ACTOR_PRINCIPAL_STATION) {
            actor_resolution_result_t resolved =
                world_resolve_station_principal(
                    w, &build.owner_principal);
            if (resolved.state != ACTOR_RESOLUTION_ONLINE ||
                resolved.slot < 0 ||
                resolved.slot >= MAX_STATIONS) {
                pending->build_progress = 1.0f;
                continue;
            }
            int target_station = resolved.slot;
            completed_asset = world_ship_asset_mint(
                w, hull_class, &build.owner_principal, target_station,
                provenance,
                hull_class == HULL_CLASS_MINER, s);
        }
        if (!completed_asset) {
            pending->build_progress = 1.0f;
            continue;
        }
        if (provenance == SHIP_ASSET_PROVENANCE_BIRTH_ASSEMBLY) {
            ship_birth_apply_material(completed_asset, &birth_material);
            if (!ship_birth_assembly_consume(
                    w, s, build_idx)) {
                ship_cleanup(&completed_asset->stored_ship);
                memset(completed_asset, 0,
                       sizeof(*completed_asset));
                memset(
                    &w->ship_birth_assemblies[s][build_idx],
                    0,
                    sizeof(w->ship_birth_assemblies[s][build_idx]));
                pending->build_progress = 0.0f;
                world_refresh_station_hull_inventories(w);
                continue;
            }
        }
        if (player_assign_slot >= 0) {
            (void)ship_asset_assign_to_player(
                w, player_assign_slot, completed_asset, s);
        }
        for (int i = build_idx;
             i < st->pending_ship_build_count - 1; i++) {
            st->pending_ship_builds[i] = st->pending_ship_builds[i + 1];
            w->ship_birth_assemblies[s][i] =
                w->ship_birth_assemblies[s][i + 1];
        }
        st->pending_ship_build_count--;
        memset(&st->pending_ship_builds[st->pending_ship_build_count],
               0, sizeof(st->pending_ship_builds[0]));
        memset(&w->ship_birth_assemblies[s][st->pending_ship_build_count],
               0, sizeof(w->ship_birth_assemblies[s][0]));
        SIM_LOG("[sim] station %d completed %s commission\n",
                s, ship_loadout_name(hull_class));
    }
}

/* Production layer v1: a nascent scaffold appears at the station center
 * when there's a pending order. Producer modules beam material to it.
 * The intake rate is layout-aware (same-ring fast, cross-ring slow).
 * When complete, the scaffold becomes LOOSE and can be towed away. */
/* module_flow_rate, module_accepts_input, step_module_flow → sim_production.c */

static int shipyard_feed_nascent_from_station_store(
    world_t *w, station_t *station, int station_idx,
    int yard_idx, scaffold_t *nascent, commodity_t material,
    int max_units) {
    if (!w || !station || !nascent || material >= COMMODITY_COUNT ||
        max_units <= 0) {
        return 0;
    }
    if (max_units > CHAIN_LOG_BATCH_MAX_EVENTS)
        max_units = CHAIN_LOG_BATCH_MAX_EVENTS;

    cargo_store_t staged = {0};
    if (!cargo_store_clone(&staged, &station->cargo_store))
        return -1;
    cargo_unit_t units[CHAIN_LOG_BATCH_MAX_EVENTS];
    size_t unit_count = 0;
    while ((int)unit_count < max_units) {
        int selected = -1;
        for (uint16_t i = 0; i < staged.manifest.count; i++) {
            const cargo_unit_t *candidate =
                &staged.manifest.units[i];
            if ((commodity_t)candidate->commodity != material)
                continue;
            cargo_receipt_station_evaluation_t evaluated =
                cargo_receipt_evaluate_at_station(
                    w, station_idx, candidate,
                    shipyard_store_chain_at(&staged, i));
            if (!evaluated.accepted) continue;
            selected = (int)i;
            break;
        }
        if (selected < 0) break;
        cargo_unit_t removed = {0};
        cargo_receipt_chain_t chain = {0};
        if (!cargo_store_remove_with_chain(
                &staged, (uint16_t)selected,
                &removed, &chain)) {
            cargo_store_cleanup(&staged);
            return -1;
        }
        units[unit_count++] = removed;
    }
    if (unit_count == 0) {
        cargo_store_cleanup(&staged);
        return 0;
    }
    if (!emit_shipyard_construction_contributions(
            w, station, station_idx, yard_idx,
            units, unit_count, nascent->build_amount,
            module_build_cost(nascent->module_type))) {
        cargo_store_cleanup(&staged);
        return -1;
    }

    cargo_store_cleanup(&station->cargo_store);
    station->cargo_store = staged;
    memset(&staged, 0, sizeof(staged));
    station->manifest_dirty = true;
    station_finished_sync(station, material);
    return (int)unit_count;
}

static void step_shipyard_manufacture(world_t *w, float dt) {
    step_station_cargo_pod_tractors(w, 0.0f);
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        if (st->pending_scaffold_count == 0) continue;

        /* Find a SHIPYARD module on this station */
        int yard_idx = -1;
        for (int i = 0; i < st->module_count; i++) {
            if (st->modules[i].type == MODULE_SHIPYARD && !st->modules[i].scaffold) {
                yard_idx = i; break;
            }
        }
        if (yard_idx < 0) continue;

        /* Process the head of the queue */
        module_type_t type = st->pending_scaffolds[0].type;
        int8_t owner = st->pending_scaffolds[0].owner;
        commodity_t mat = module_build_material(type);
        float needed = module_build_cost(type);

        /* Make sure a nascent scaffold exists at the station center.
         * If a previously-completed scaffold is still in the construction
         * area, wait for it to drift clear before starting the next one. */
        int nidx = find_nascent_scaffold(w, s);
        if (nidx < 0) {
            if (construction_area_blocked(w, s)) continue;
            nidx = spawn_scaffold(w, type, st->pos, (int)owner);
            if (nidx < 0) continue; /* no slots */
            w->scaffolds[nidx].state = SCAFFOLD_NASCENT;
            w->scaffolds[nidx].built_at_station = s;
            w->scaffolds[nidx].build_amount = 0.0f;
            w->scaffolds[nidx].vel = v2(0.0f, 0.0f);
            w->scaffolds[nidx].pos = st->pos;
        }
        scaffold_t *nascent = &w->scaffolds[nidx];

        /* Pull physical loose pod units first; station inventory remains as
         * a transitional fallback for legacy saves and NPC flows. */
        if (nascent->build_amount < needed) {
            float room = needed - nascent->build_amount;
            int room_units = (int)ceilf(room - 0.0001f);
            int pod_units = shipyard_feed_nascent_from_loose_pods(
                w, st, s, yard_idx, nascent, mat, room_units);
            if (pod_units < 0) continue;
            if (pod_units > 0) {
                nascent->build_amount += (float)pod_units;
                if (nascent->build_amount > needed)
                    nascent->build_amount = needed;
            }

            room = needed - nascent->build_amount;
            if (room > 0.01f) {
                float rate = shipyard_intake_rate(st, yard_idx, mat);
                int rate_units =
                    (int)floorf((nascent->age + dt) * rate + 0.0001f) -
                    (int)floorf(nascent->age * rate + 0.0001f);
                int remaining_units = (int)ceilf(room - 0.0001f);
                if (rate_units > remaining_units) rate_units = remaining_units;
                if (rate_units > 0) {
                    int stored_units =
                        shipyard_feed_nascent_from_station_store(
                            w, st, s, yard_idx, nascent,
                            mat, rate_units);
                    if (stored_units < 0) continue;
                    nascent->build_amount += (float)stored_units;
                    if (nascent->build_amount > needed)
                        nascent->build_amount = needed;
                }
            }
        }

        /* Manufacture complete: nascent → loose, eject from the center */
        if (nascent->build_amount >= needed) {
            nascent->state = SCAFFOLD_LOOSE;
            nascent->built_at_station = -1;
            nascent->build_amount = 0.0f;
            /* Eject in a deterministic direction based on time so successive
             * builds spread around the station instead of stacking. Push
             * hard enough to clear the inner ring quickly. */
            float angle = (float)(w->time * 0.7f); /* slow rotation through directions */
            vec2 dir = v2_from_angle(angle);
            nascent->pos = v2_add(st->pos, v2_scale(dir, 12.0f));
            nascent->vel = v2_scale(dir, 90.0f);
            /* Shift queue */
            for (int i = 0; i < st->pending_scaffold_count - 1; i++) {
                st->pending_scaffolds[i] = st->pending_scaffolds[i + 1];
            }
            st->pending_scaffold_count--;
            emit_event(w, (sim_event_t){
                .type = SIM_EVENT_SCAFFOLD_READY,
                .scaffold_ready = { .station = s, .module_type = (int)type },
            });
            SIM_LOG("[sim] station %d manufactured %s scaffold\n", s, module_type_name(type));
        }
    }
}

int spawn_scaffold(world_t *w, module_type_t type, vec2 pos, int owner) {
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        if (w->scaffolds[i].active) continue;
        scaffold_t *sc = &w->scaffolds[i];
        memset(sc, 0, sizeof(*sc));
        sc->active = true;
        sc->module_type = type;
        sc->state = SCAFFOLD_LOOSE;
        sc->owner = owner;
        sc->pos = pos;
        sc->vel = v2(0.0f, 0.0f);
        sc->radius = SCAFFOLD_RADIUS;
        sc->rotation = 0.0f;
        sc->spin = 0.3f + (float)(w->rng % 100) * 0.004f;
        w->rng = w->rng * 1103515245u + 12345u;
        sc->age = 0.0f;
        sc->placed_station = -1;
        sc->placed_ring = -1;
        sc->placed_slot = -1;
        world_scaffold_clear_tractor(w, i);
        sc->built_at_station = -1;
        sc->build_amount = 0.0f;
        return i;
    }
    return -1; /* no free slot */
}

/* Snap range: how close a LOOSE scaffold must be to a ring slot for the
 * station to reach out and grab it. */
#define SCAFFOLD_SNAP_RANGE 200.0f
/* How fast the station's tendrils pull a scaffold into position.
 * #define instead of static const float so MSVC accepts SCAFFOLD_SNAP_PULL
 * * 3.0f as a constant initializer for the static SCAFFOLD_SNAP tractor
 * beam below — clang/gcc treat const float as a constant expression but
 * MSVC does not. */
#define SCAFFOLD_SNAP_PULL  4.0f
/* Distance threshold to finalize placement. */
#define SCAFFOLD_SNAP_ARRIVE 8.0f

/* Find the open ring slot on a station that best matches a scaffold's
 * approach. The RING is chosen by the scaffold's distance from the station
 * center (closest ring radius wins). The SLOT is chosen by the scaffold's
 * angle around the station. This lets the player aim by flying to the
 * inner area for ring 1, outer area for ring 3, and aiming the angle. */
static bool find_nearest_open_slot(const station_t *st, vec2 pos,
                                   module_type_t type,
                                   int *out_ring, int *out_slot) {
    vec2 delta = v2_sub(pos, st->pos);
    float dist = v2_len(delta);
    if (dist > SCAFFOLD_SNAP_RANGE + STATION_RING_RADIUS[STATION_NUM_RINGS]) return false;

    bool grid = station_uses_hex_grid(st);
    if (grid || station_has_yard_berths(st)) {
        float best = SCAFFOLD_SNAP_RANGE * SCAFFOLD_SNAP_RANGE;
        bool found = false;
        for (int ring = 1; ring <= STATION_NUM_RINGS; ring++) {
            if (grid ? ring > station_max_plannable_ring(st)
                     : (ring > 1 && !ring_has_dock(st, ring - 1))) continue;
            for (int slot = 0; slot < STATION_RING_SLOTS[ring]; slot++) {
                if (station_placement_validate(st, type, ring, slot,
                        STATION_PLACEMENT_SCAFFOLD) != STATION_PLACEMENT_OK) continue;
                float d = v2_dist_sq(pos, module_world_pos_ring(st, ring, slot));
                if (d >= best) continue;
                best = d;
                *out_ring = ring;
                *out_slot = slot;
                found = true;
            }
        }
        return found;
    }

    /* Pick ring by distance match — closest STATION_RING_RADIUS wins */
    int best_ring = -1;
    float best_ring_diff = 1e18f;
    for (int ring = 1; ring <= STATION_NUM_RINGS; ring++) {
        if (ring > 1 && !ring_has_dock(st, ring - 1)) continue; /* dock gates next ring */
        /* Check if any slot on this ring satisfies the canonical physical
         * placement contract for this scaffold type. */
        int slots = STATION_RING_SLOTS[ring];
        bool any_valid = false;
        for (int slot = 0; slot < slots; slot++) {
            if (station_placement_validate(
                    st, type, ring, slot, STATION_PLACEMENT_SCAFFOLD) ==
                STATION_PLACEMENT_OK) {
                any_valid = true;
                break;
            }
        }
        if (!any_valid) continue;
        float ring_r = STATION_RING_RADIUS[ring];
        float diff = fabsf(dist - ring_r);
        if (diff < best_ring_diff) {
            best_ring_diff = diff;
            best_ring = ring;
        }
    }
    if (best_ring < 0) return false;

    /* Pick the open slot on that ring whose angle best matches the
     * scaffold's angle (slot angle includes ring rotation). */
    float scaffold_angle = fixp_atan2f(delta.y, delta.x);
    int best_slot = -1;
    float best_slot_diff = 1e18f;
    int slots = STATION_RING_SLOTS[best_ring];
    for (int slot = 0; slot < slots; slot++) {
        if (station_placement_validate(
                st, type, best_ring, slot, STATION_PLACEMENT_SCAFFOLD) !=
            STATION_PLACEMENT_OK) continue;
        float slot_angle = module_angle_ring(st, best_ring, slot);
        float diff = fabsf(wrap_angle(slot_angle - scaffold_angle));
        if (diff < best_slot_diff) {
            best_slot_diff = diff;
            best_slot = slot;
        }
    }
    if (best_slot < 0) return false;

    *out_ring = best_ring;
    *out_slot = best_slot;
    return true;
}

/* Convert a snapped scaffold into a station module.  The shipyard already
 * consumed the scaffold's full material bill during fabrication, so placing
 * it begins assembly fully supplied.  The normal construction timer still
 * runs; placement must never charge the same material a second time. */
static bool finalize_scaffold_placement(world_t *w, scaffold_t *sc) {
    station_t *st = &w->stations[sc->placed_station];
    station_placement_status_t placement = station_placement_validate(
        st, sc->module_type, sc->placed_ring, sc->placed_slot,
        STATION_PLACEMENT_SCAFFOLD);
    if (placement != STATION_PLACEMENT_OK) return false;
    commodity_t commodity = station_default_module_commodity(st, sc->module_type);
    station_module_t *m = station_module_append(
        st, sc->module_type, (uint8_t)sc->placed_ring,
        (uint8_t)sc->placed_slot, true, 1.0f, commodity);
    if (!m) {
        return false;
    }
    /* If this slot was planned, fulfill the plan (remove it). */
    for (int p = 0; p < st->placement_plan_count; p++) {
        if (st->placement_plans[p].ring == sc->placed_ring &&
            st->placement_plans[p].slot == sc->placed_slot) {
            for (int q = p; q < st->placement_plan_count - 1; q++)
                st->placement_plans[q] = st->placement_plans[q + 1];
            st->placement_plan_count--;
            break;
        }
    }
    SIM_LOG("[sim] placed supplied %s at station %d ring %d slot %d\n",
            module_type_name(sc->module_type), sc->placed_station,
            sc->placed_ring, sc->placed_slot);
    sc->active = false;
    return true;
}

static void step_scaffolds(world_t *w, float dt) {
    step_shipyard_manufacture(w, dt);
    sim_world_integrate_bodies(w, SIM_BODY_PHASE_SCAFFOLD_AMBIENT, dt);
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        scaffold_t *sc = &w->scaffolds[i];
        if (!sc->active) continue;

        /* Nascent scaffolds: anchored at station center, no movement */
        if (sc->state == SCAFFOLD_NASCENT) {
            if (sc->built_at_station >= 0 && sc->built_at_station < MAX_STATIONS) {
                sc->pos = w->stations[sc->built_at_station].pos;
            }
            continue;
        }

        if (sc->state == SCAFFOLD_LOOSE) {
            /* Station vortex: loose scaffolds near active stations orbit */
            for (int s = 0; s < MAX_STATIONS; s++) {
                station_t *st = &w->stations[s];
                if (!station_is_active(st)) continue;
                vec2 delta = v2_sub(st->pos, sc->pos);
                float dist = v2_len(delta);
                float vortex_range = st->dock_radius * 2.0f;
                if (dist > vortex_range) continue;
                bool yard = station_has_yard_berths(st);
                if (!yard && dist < 10.0f) continue;
                vec2 norm = dist > 0.001f ? v2_scale(delta, 1.0f / dist) : v2(-1, 0);
                vec2 tangent = v2(-norm.y, norm.x);
                float orbit_speed = 15.0f;
                float pull = 5.0f;
                if (yard) {
                    /* Send finished kits and stranded older orders past the solid arms. */
                    float orbit = station_collision_envelope_radius(st) + sc->radius + 24.0f;
                    pull = clampf((dist - orbit) * 2.0f, -120.0f, pull);
                }
                sc->vel = v2_add(sc->vel, v2_scale(tangent, orbit_speed * dt));
                sc->vel = v2_add(sc->vel, v2_scale(norm, pull * dt));
            }

            /* Planned station tractor: blueprints pull founding relays
             * straight toward center. No orbit — ghosts aren't rotating.
             * On arrival, materialize the ghost into a real station.
             * Non-relay module scaffolds wait until the outpost is active. */
            for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
                station_t *st = &w->stations[s];
                if (!st->planned) continue;
                if (sc->module_type != MODULE_SIGNAL_RELAY) continue;
                vec2 delta = v2_sub(st->pos, sc->pos);
                float dist_sq = v2_len_sq(delta);
                const float PLAN_PULL_RANGE = 800.0f;
                if (dist_sq > PLAN_PULL_RANGE * PLAN_PULL_RANGE) continue;
                float dist = fixp_sqrtf(dist_sq);
                /* Constant-pull beam from blueprint center to scaffold.
                 * Legacy 25*(1 + 2*(1-d/range)) ranged from 25 (at
                 * d=range) to 75 (at d=0) with average ~50. Modeling
                 * as a fixed 50 with no falloff matches the average
                 * impulse the legacy delivered over a typical
                 * approach trajectory, and means scaffolds at the
                 * edge of pull range still get engaged at half the
                 * legacy peak (vs zero with linear falloff). */
                static const tractor_beam_t PLAN_BLUEPRINT = {
                    .rest_length     = 0.0f,
                    .pull_strength   = 0.0f,
                    .push_strength   = 0.0f,
                    .pull_constant   = 50.0f,
                    .push_constant   = 0.0f,
                    .range           = 800.0f,   /* PLAN_PULL_RANGE */
                    .axial_damping   = 3.0f,
                    /* Tangent damping matches axial (= legacy isotropic
                     * drag 3.0). Lowering breaks placement timing on
                     * test_outpost_*. Worth revisiting once playtest
                     * confirms the pull feels right. */
                    .tangent_damping = 3.0f,
                    .speed_cap       = 0.0f,
                    .falloff         = TRACTOR_FALLOFF_CONSTANT,
                };
                tractor_anchor_t plan_src = { .pos = st->pos, .vel = NULL,     .inv_mass = 0.0f };
                tractor_anchor_t plan_tgt = { .pos = sc->pos, .vel = &sc->vel, .inv_mass = 1.0f };
                (void)tractor_apply(&plan_src, &plan_tgt, &PLAN_BLUEPRINT, dt);
                /* Materialize on arrival */
                if (dist < 40.0f) {
                    st->planned = false;
                    st->scaffold = true;
                    st->scaffold_progress = 0.0f;
                    st->radius = OUTPOST_RADIUS;
                    st->dock_radius = OUTPOST_DOCK_RADIUS;
                    st->signal_range = OUTPOST_SIGNAL_RANGE;
                    add_module_at(st, MODULE_DOCK, 0, 0xFF);
                    rebuild_station_services(st);
                    int chosen_ring = 1, chosen_slot = 0;
                    for (int p = 0; p < st->placement_plan_count; p++) {
                        if (st->placement_plans[p].type == sc->module_type) {
                            chosen_ring = st->placement_plans[p].ring;
                            chosen_slot = st->placement_plans[p].slot;
                            for (int q = p; q < st->placement_plan_count - 1; q++)
                                st->placement_plans[q] = st->placement_plans[q + 1];
                            st->placement_plan_count--;
                            break;
                        }
                    }
                    if (station_placement_validate(
                            st, sc->module_type, chosen_ring, chosen_slot,
                            STATION_PLACEMENT_SCAFFOLD) ==
                        STATION_PLACEMENT_OK) {
                        commodity_t commodity = station_default_module_commodity(
                            st, sc->module_type);
                        (void)station_module_append(
                            st, sc->module_type, (uint8_t)chosen_ring,
                            (uint8_t)chosen_slot, true, 0.0f, commodity);
                    }
                    sc->active = false;
                    emit_event(w, (sim_event_t){
                        .type = SIM_EVENT_OUTPOST_PLACED,
                        .outpost_placed = { .slot = s },
                    });
                    break;
                }
            }
            if (!sc->active) continue; /* consumed by planned station above */

            /* Check if near an open ring slot on active outpost */
            for (int s = SIGNAL_FIRST_OUTPOST_INDEX; s < MAX_STATIONS; s++) {
                station_t *st = &w->stations[s];
                if (!station_is_active(st)) continue;
                int ring, slot;
                if (find_nearest_open_slot(st, sc->pos, sc->module_type,
                                           &ring, &slot)) {
                    sc->state = SCAFFOLD_SNAPPING;
                    sc->placed_station = s;
                    sc->placed_ring = ring;
                    sc->placed_slot = slot;
                    sc->vel = v2(0.0f, 0.0f);
                    break;
                }
            }
        }

        if (sc->state == SCAFFOLD_SNAPPING) {
            /* Station tendrils pull the scaffold toward its target slot.
             * The target rotates with the ring, so we chase it each frame. */
            station_t *st = &w->stations[sc->placed_station];
            vec2 target = module_world_pos_ring(st, sc->placed_ring, sc->placed_slot);
            vec2 delta = v2_sub(target, sc->pos);
            float dist = v2_len(delta);

            if (dist < SCAFFOLD_SNAP_ARRIVE) {
                /* Close enough — lock into place and become a module */
                sc->pos = target;
                if (!finalize_scaffold_placement(w, sc)) {
                    sc->state = SCAFFOLD_LOOSE;
                    sc->placed_station = -1;
                    sc->placed_ring = -1;
                    sc->placed_slot = -1;
                }
                continue; /* scaffold is now deactivated */
            }

            /* Spring pull toward the rotating target slot. Legacy used
             * K*d*(1+2*(1-d/range)) which integrates to ~7K total
             * impulse over the snap range. A constant-K spring with
             * pull_strength=12 (= 3*SCAFFOLD_SNAP_PULL) and no falloff
             * delivers slightly stronger total impulse than the legacy,
             * which keeps the snap fast enough to satisfy the existing
             * 5-sim-second test windows. */
            (void)dist;
            static const tractor_beam_t SCAFFOLD_SNAP = {
                .rest_length     = 0.0f,
                .pull_strength   = SCAFFOLD_SNAP_PULL * 3.0f,   /* K = 12 */
                .push_strength   = 0.0f,
                .pull_constant   = 0.0f,
                .push_constant   = 0.0f,
                /* No range gate — the SNAPPING state itself guarantees
                 * the scaffold is supposed to be converging. A range
                 * gate would disable damping past the limit and let an
                 * overshooting scaffold fly off into the void. */
                .range           = 0.0f,
                .axial_damping   = 5.0f,
                /* Tangent matches axial (= legacy isotropic drag 5.0).
                 * The target slot rotates with the ring; without strong
                 * tangent damping the scaffold orbits the rotating slot
                 * instead of converging on it. */
                .tangent_damping = 5.0f,
                .speed_cap       = 0.0f,
                .falloff         = TRACTOR_FALLOFF_CONSTANT,
            };
            tractor_anchor_t snap_src = { .pos = target,  .vel = NULL,     .inv_mass = 0.0f };
            tractor_anchor_t snap_tgt = { .pos = sc->pos, .vel = &sc->vel, .inv_mass = 1.0f };
            (void)tractor_apply(&snap_src, &snap_tgt, &SCAFFOLD_SNAP, dt);

            /* Safety: if station was destroyed or slot got taken, release back to LOOSE */
            if (!station_is_active(st)) {
                sc->state = SCAFFOLD_LOOSE;
                sc->placed_station = -1;
            }
        }

        /* SCAFFOLD_TOWING: position controlled by tow physics in step_player */
        /* SCAFFOLD_PLACED: static, owned by station module system */
    }
    sim_world_integrate_bodies(w, SIM_BODY_PHASE_SCAFFOLD_SNAPPING, dt);
}

/* ================================================================== */
/* Public: world_sim_step                                             */
/* ================================================================== */

/* Signal-channel append. Returns the new message's id (0 on reject).
 * sender_station == -1 is allowed for system-origin posts (e.g. map
 * events). Text is trimmed to SIGNAL_CHANNEL_TEXT_MAX-1 chars;
 * audio_url must be empty or start with https: (enforced by the
 * REST handler, not this helper). */
/* Compute a block's entry_hash given its content and the prev block's hash.
 * Layout hashed: prev_hash(32) || id(8 LE) || ts(4 LE) || sender(2 LE) ||
 * text_len(1) || audio_len(1) || fixed text bytes || fixed audio bytes.
 * Stable across restarts and covers record padding as well as visible data. */
static void signal_chain_hash_block(const uint8_t prev_hash[32],
                                    const signal_channel_msg_t *m,
                                    uint8_t out[32]) {
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, prev_hash, 32);
    uint8_t header[16];
    for (int k = 0; k < 8; k++) header[k]      = (uint8_t)(m->id >> (8 * k));
    for (int k = 0; k < 4; k++) header[8 + k]  = (uint8_t)(m->timestamp_ms >> (8 * k));
    header[12] = (uint8_t)(m->sender_station & 0xFF);
    header[13] = (uint8_t)((uint16_t)m->sender_station >> 8);
    header[14] = m->text_len;
    header[15] = m->audio_len;
    sha256_update(&ctx, header, sizeof(header));
    sha256_update(&ctx, m->text, sizeof(m->text));
    sha256_update(&ctx, m->audio_url, sizeof(m->audio_url));
    sha256_final(&ctx, out);
}

static bool signal_chain_hash_is_zero(const uint8_t hash[32]) {
    for (int i = 0; i < 32; i++) {
        if (hash[i] != 0) return false;
    }
    return true;
}

#define SIGNAL_CHAIN_PATH "chain/signal-channel.v2"
#define SIGNAL_CHAIN_MAGIC 0x32564353u /* "SCV2" in little endian */
#define SIGNAL_CHAIN_VERSION 1u
#define SIGNAL_CHAIN_RECORD_SIZE 544u

#if defined(SIGNAL_SERVER_PERSISTENCE)
static void signal_chain_store_u16(uint8_t *out, uint16_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void signal_chain_store_u32(uint8_t *out, uint32_t value) {
    for (int i = 0; i < 4; i++) out[i] = (uint8_t)(value >> (8 * i));
}

static void signal_chain_store_u64(uint8_t *out, uint64_t value) {
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(value >> (8 * i));
}
#endif

static uint16_t signal_chain_load_u16(const uint8_t *in) {
    return (uint16_t)in[0] | ((uint16_t)in[1] << 8);
}

static uint32_t signal_chain_load_u32(const uint8_t *in) {
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) value |= (uint32_t)in[i] << (8 * i);
    return value;
}

static uint64_t signal_chain_load_u64(const uint8_t *in) {
    uint64_t value = 0;
    for (int i = 0; i < 8; i++) value |= (uint64_t)in[i] << (8 * i);
    return value;
}

#if defined(SIGNAL_SERVER_PERSISTENCE)
static void signal_chain_encode_record(
    const uint8_t prev_hash[32], const signal_channel_msg_t *m,
    uint8_t out[SIGNAL_CHAIN_RECORD_SIZE]
) {
    memset(out, 0, SIGNAL_CHAIN_RECORD_SIZE);
    signal_chain_store_u32(out, SIGNAL_CHAIN_MAGIC);
    signal_chain_store_u16(out + 4, SIGNAL_CHAIN_VERSION);
    memcpy(out + 8, prev_hash, 32);
    signal_chain_store_u64(out + 40, m->id);
    signal_chain_store_u32(out + 48, m->timestamp_ms);
    signal_chain_store_u16(out + 52, (uint16_t)m->sender_station);
    out[54] = m->text_len;
    out[55] = m->audio_len;
    memcpy(out + 56, m->text, SIGNAL_CHANNEL_TEXT_MAX);
    memcpy(out + 256, m->audio_url, SIGNAL_CHANNEL_AUDIO_MAX);
    memcpy(out + 512, m->entry_hash, 32);
}
#endif

static bool signal_chain_decode_record(
    const uint8_t in[SIGNAL_CHAIN_RECORD_SIZE], uint8_t prev_hash[32],
    signal_channel_msg_t *m
) {
    if (signal_chain_load_u32(in) != SIGNAL_CHAIN_MAGIC ||
        signal_chain_load_u16(in + 4) != SIGNAL_CHAIN_VERSION ||
        signal_chain_load_u16(in + 6) != 0) {
        return false;
    }
    memset(m, 0, sizeof(*m));
    memcpy(prev_hash, in + 8, 32);
    m->id = signal_chain_load_u64(in + 40);
    m->timestamp_ms = signal_chain_load_u32(in + 48);
    m->sender_station = (int16_t)signal_chain_load_u16(in + 52);
    m->text_len = in[54];
    m->audio_len = in[55];
    if (m->id == 0 || m->text_len == 0 ||
        m->text_len >= SIGNAL_CHANNEL_TEXT_MAX ||
        m->sender_station < -1 || m->sender_station >= MAX_STATIONS) {
        return false;
    }
    memcpy(m->text, in + 56, SIGNAL_CHANNEL_TEXT_MAX);
    memcpy(m->audio_url, in + 256, SIGNAL_CHANNEL_AUDIO_MAX);
    memcpy(m->entry_hash, in + 512, 32);
    if (m->text[m->text_len] != '\0' ||
        m->audio_url[m->audio_len] != '\0') {
        return false;
    }
    uint8_t expected[32];
    signal_chain_hash_block(prev_hash, m, expected);
    return memcmp(expected, m->entry_hash, sizeof(expected)) == 0;
}

/* Append only after a complete, durable record can be published. The single
 * file preserves the global feed order; old per-station raw-struct files are
 * deliberately not replayed because they cannot prove their linkage. */
static bool signal_chain_disk_enabled = false;
#ifdef SIGNAL_SAVE_TESTING
static bool signal_chain_test_write_failure = false;

void signal_chain_test_set_write_failure(bool enabled) {
    signal_chain_test_write_failure = enabled;
}
#endif

void signal_chain_set_disk_enabled(bool enabled) {
    signal_chain_disk_enabled = enabled;
}

static bool signal_chain_persist(const uint8_t prev_hash[32],
                                 const signal_channel_msg_t *m) {
    if (!signal_chain_disk_enabled) return true;
#if !defined(SIGNAL_SERVER_PERSISTENCE)
    (void)prev_hash;
    (void)m;
    return false;
#else
#ifdef SIGNAL_SAVE_TESTING
    if (signal_chain_test_write_failure) return false;
#endif
    bool created_dir = false;
#ifdef _WIN32
    if (_mkdir("chain") == 0) created_dir = true;
#else
    if (mkdir("chain", 0755) == 0) created_dir = true;
#endif
    else if (errno != EEXIST) {
        return false;
    }

    FILE *f = fopen(SIGNAL_CHAIN_PATH, "ab+");
    if (!f) return false;
    bool new_file = false;
    long original_end = -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        original_end = ftell(f);
        new_file = original_end == 0;
    }
    uint8_t record[SIGNAL_CHAIN_RECORD_SIZE];
    signal_chain_encode_record(prev_hash, m, record);
    bool ok = original_end >= 0 &&
              fwrite(record, 1, sizeof(record), f) == sizeof(record) &&
              persistence_flush_durable(f);
    if (fclose(f) != 0) ok = false;
    if (ok && (new_file || created_dir))
        ok = persistence_sync_parent_dir(SIGNAL_CHAIN_PATH);
    if (!ok) {
        if (new_file) {
            (void)remove(SIGNAL_CHAIN_PATH);
        } else if (original_end >= 0) {
#ifdef _WIN32
            FILE *rollback = fopen(SIGNAL_CHAIN_PATH, "rb+");
            if (rollback) {
                (void)_chsize_s(_fileno(rollback), (size_t)original_end);
                (void)fclose(rollback);
            }
#else
            if (truncate(SIGNAL_CHAIN_PATH, (off_t)original_end) != 0)
                ok = false;
#endif
        }
    }
    return ok;
#endif
}

uint64_t signal_channel_post(world_t *w, int sender_station, const char *text, const char *audio_url) {
    if (!w || !text || text[0] == '\0' || sender_station < -1 ||
        sender_station >= MAX_STATIONS) return 0;
    signal_channel_t *ch = &w->signal_channel;

    /* Prev hash = the durable replay tail, or genesis (zeroes). Fall back
     * to the ring tail for older in-memory test fixtures that predate
     * signal_channel_t::last_hash. */
    uint8_t prev_hash[32] = {0};
    memcpy(prev_hash, ch->last_hash, sizeof(prev_hash));
    if (signal_chain_hash_is_zero(prev_hash) && ch->count > 0) {
        int prev_slot = (ch->head - 1 + SIGNAL_CHANNEL_CAPACITY) % SIGNAL_CHANNEL_CAPACITY;
        memcpy(prev_hash, ch->msgs[prev_slot].entry_hash, 32);
    }

    if (ch->next_id == UINT64_MAX) return 0;
    signal_channel_msg_t staged;
    memset(&staged, 0, sizeof(staged));
    signal_channel_msg_t *m = &staged;
    m->id = ch->next_id + 1u;
    double timestamp_ms = (double)w->time * 1000.0;
    if (!isfinite(timestamp_ms) || timestamp_ms <= 0.0)
        m->timestamp_ms = 0;
    else if (timestamp_ms >= (double)UINT32_MAX)
        m->timestamp_ms = UINT32_MAX;
    else
        m->timestamp_ms = (uint32_t)timestamp_ms;
    m->sender_station = (int16_t)sender_station;
    size_t tn = strlen(text);
    if (tn > SIGNAL_CHANNEL_TEXT_MAX - 1) tn = SIGNAL_CHANNEL_TEXT_MAX - 1;
    memcpy(m->text, text, tn);
    m->text[tn] = '\0';
    m->text_len = (uint8_t)tn;
    if (audio_url && audio_url[0]) {
        size_t an = strlen(audio_url);
        if (an > SIGNAL_CHANNEL_AUDIO_MAX - 1) an = SIGNAL_CHANNEL_AUDIO_MAX - 1;
        memcpy(m->audio_url, audio_url, an);
        m->audio_url[an] = '\0';
        m->audio_len = (uint8_t)(an > 255 ? 255 : an);
    }

    /* Seal and durably append before publishing any in-memory state. */
    signal_chain_hash_block(prev_hash, m, m->entry_hash);
    if (!signal_chain_persist(prev_hash, m)) return 0;

    int slot = ch->head;
    ch->msgs[slot] = staged;
    ch->next_id = staged.id;
    memcpy(ch->last_hash, m->entry_hash, sizeof(ch->last_hash));

    ch->head = (ch->head + 1) % SIGNAL_CHANNEL_CAPACITY;
    if (ch->count < SIGNAL_CHANNEL_CAPACITY) ch->count++;
    return m->id;
}

/* Replay a bounded, authenticated tail of the global feed on server boot. */
void signal_chain_load(world_t *w) {
    if (!w) return;
    signal_channel_t *ch = &w->signal_channel;
    memset(ch, 0, sizeof(*ch));
    FILE *f = fopen(SIGNAL_CHAIN_PATH, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) {
        (void)fclose(f);
        return;
    }
    long bytes = ftell(f);
    if (bytes <= 0 || (bytes % (long)SIGNAL_CHAIN_RECORD_SIZE) != 0) {
        (void)fclose(f);
        return;
    }
    uint64_t total = (uint64_t)bytes / SIGNAL_CHAIN_RECORD_SIZE;
    size_t retained = total > SIGNAL_CHANNEL_CAPACITY
        ? SIGNAL_CHANNEL_CAPACITY : (size_t)total;
    uint64_t skip = total - retained;
    if (skip > (uint64_t)LONG_MAX / SIGNAL_CHAIN_RECORD_SIZE ||
        fseek(f, (long)(skip * SIGNAL_CHAIN_RECORD_SIZE), SEEK_SET) != 0) {
        (void)fclose(f);
        return;
    }

    signal_channel_msg_t *messages =
        (signal_channel_msg_t *)calloc(retained, sizeof(*messages));
    uint8_t (*prev_hashes)[32] = calloc(retained, sizeof(*prev_hashes));
    bool valid = messages && prev_hashes;
    for (size_t i = 0; valid && i < retained; i++) {
        uint8_t record[SIGNAL_CHAIN_RECORD_SIZE];
        valid = fread(record, 1, sizeof(record), f) == sizeof(record) &&
                signal_chain_decode_record(record, prev_hashes[i],
                                           &messages[i]);
        if (valid && i > 0) {
            valid = messages[i].id == messages[i - 1u].id + 1u &&
                    memcmp(prev_hashes[i], messages[i - 1u].entry_hash,
                           32) == 0;
        }
    }
    if (fclose(f) != 0) valid = false;
    if (valid && retained > 0) {
        for (size_t i = 0; i < retained; i++) {
            ch->msgs[ch->head] = messages[i];
            ch->head = (ch->head + 1) % SIGNAL_CHANNEL_CAPACITY;
            ch->count++;
        }
        ch->next_id = messages[retained - 1u].id;
        memcpy(ch->last_hash, messages[retained - 1u].entry_hash, 32);
    }
    free(prev_hashes);
    free(messages);
}

/* Iterate messages in post order (oldest first) via callback-free index
 * walk. Caller passes index 0..count-1 and receives a pointer. */
const signal_channel_msg_t *signal_channel_at(const world_t *w, int i) {
    const signal_channel_t *ch = &w->signal_channel;
    if (i < 0 || i >= ch->count) return NULL;
    int start = (ch->head - ch->count + SIGNAL_CHANNEL_CAPACITY) % SIGNAL_CHANNEL_CAPACITY;
    int slot = (start + i) % SIGNAL_CHANNEL_CAPACITY;
    return &ch->msgs[slot];
}

/* Spoke spring + drag dynamics constants. Tuned so the steady-state
 * phase lag at the drift-bias velocity is a visible 15-25° per spoke
 * group — enough to read as "the ring is being dragged" but well
 * shy of 90° where the spring would flip. Per-spoke stiffness sums
 * linearly: a station with many spokes between two rings tracks
 * tightly, a station with one is loose. */
#define RING_SPOKE_K        2.5f   /* spring constant per spoke (torque/rad) */
#define RING_DRAG_MU        0.6f   /* angular drag coefficient (torque per rad/s) */
#define RING_INERTIA_I      1.0f   /* moment of inertia per ring */
/* Drift bias: ambient torque applied per ring. arm_speed[r] * this
 * keeps a perfectly balanced station drifting (so an idle station
 * still rotates) and matches the legacy kinematic driver — at zero
 * spoke load, omega settles at arm_speed[r] * BIAS / DRAG_MU. With
 * BIAS = DRAG_MU, the steady-state omega equals arm_speed exactly,
 * so the legacy seed code (`arm_speed[1] = STATION_RING_SPEED`)
 * keeps Prospect's ring-2 spinning at the same rate as before. */
#define RING_DRIVE_BIAS_K   0.6f
/* Hard clamp on per-ring angular velocity. Prevents pathologically
 * asymmetric station layouts from driving a ring into a runaway
 * positive-feedback loop while still letting normal spoke balance
 * settle freely. ~4× the legacy STATION_RING_SPEED (0.04 rad/s). */
#define RING_OMEGA_MAX      0.16f
/* How long after a producer's last activity its tractor beam keeps
 * pulling (and rendering) at full strength. Pulse decays linearly
 * to 0 over this many seconds. */
#define RING_PULSE_LINGER_SEC 1.5f

/* Station jostle constants. Personal space = (a.dock_radius +
 * b.dock_radius) × FACTOR; below that, a spring force scaled by
 * overlap depth pushes them apart. Drag is high so transients die
 * out within ~1-2 seconds. K stays small so motion reads as "very
 * slowly settling" — well below STATION_RING_SPEED. */
#define STATION_PERSONAL_SPACE_FACTOR 1.5f
#define STATION_JOSTLE_K              4.0f   /* spring stiffness per unit overlap */
#define STATION_JOSTLE_DRAG           1.5f   /* per-second velocity decay */
#define STATION_JOSTLE_MAX_SPEED      8.0f   /* cap so things don't go ballistic */

void step_station_jostle(world_t *w, float dt) {
    /* Two passes:
     *   1. Sum pairwise repulsion impulses into each station's
     *      jostle_vel.
     *   2. Integrate jostle_vel onto pos with drag. */
    for (int a = 0; a < MAX_STATIONS; a++) {
        station_t *sa = &w->stations[a];
        if (!station_is_active(sa)) continue;
        if (sa->dock_radius <= 0.0f) continue;
        for (int b = a + 1; b < MAX_STATIONS; b++) {
            station_t *sb = &w->stations[b];
            if (!station_is_active(sb)) continue;
            if (sb->dock_radius <= 0.0f) continue;
            vec2 delta = v2_sub(sa->pos, sb->pos);
            float dist_sq = v2_len_sq(delta);
            float personal = (sa->dock_radius + sb->dock_radius) * STATION_PERSONAL_SPACE_FACTOR;
            if (dist_sq >= personal * personal) continue;
            float dist = fixp_sqrtf(dist_sq);
            float overlap = personal - dist;
            if (dist < 0.001f) {
                /* Coincident — pick an arbitrary direction so the
                 * pair doesn't sit at distance 0 forever. */
                delta = v2(1.0f, 0.0f);
                dist = 1.0f;
            }
            vec2 dir = v2_scale(delta, 1.0f / dist);
            float impulse = STATION_JOSTLE_K * overlap * dt;
            sa->jostle_vel = v2_add(sa->jostle_vel, v2_scale(dir, +impulse));
            sb->jostle_vel = v2_add(sb->jostle_vel, v2_scale(dir, -impulse));
        }
    }
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_is_active(st)) continue;
        /* Drag */
        float decay = 1.0f - STATION_JOSTLE_DRAG * dt;
        if (decay < 0.0f) decay = 0.0f;
        st->jostle_vel = v2_scale(st->jostle_vel, decay);
        /* Cap absolute speed */
        float speed_sq = v2_len_sq(st->jostle_vel);
        if (speed_sq > STATION_JOSTLE_MAX_SPEED * STATION_JOSTLE_MAX_SPEED) {
            float speed = fixp_sqrtf(speed_sq);
            st->jostle_vel = v2_scale(st->jostle_vel, STATION_JOSTLE_MAX_SPEED / speed);
        }
        /* Integrate onto pos */
        st->pos = v2_add(st->pos, v2_scale(st->jostle_vel, dt));
    }
}

/* Apply one spoke's spring torque to its two endpoint rings. Equal-and-
 * opposite (Newton's third) so the spoke conserves angular momentum
 * within the station. Same-ring spokes (rb == ra) net to zero and are
 * skipped — their torque contribution would cancel anyway, but the
 * skip also keeps the renderer/physics agreement clean. Out-of-bounds
 * rings or scaffolded hoppers are no-ops. */
static void apply_spoke_torque(const station_t *st,
                               const station_module_t *prod, float wa, int ra,
                               int hop, float pulse, float net_torque[]) {
    if (hop < 0) return;
    const station_module_t *hm = &st->modules[hop];
    if (hm->scaffold) return;
    int rb = (int)hm->ring;
    if (rb < 1 || rb > STATION_NUM_RINGS) return;
    if (rb == ra) return;
    int slots_b = STATION_RING_SLOTS[rb];
    if (slots_b <= 0) return;
    float alpha_b = TWO_PI_F * (float)hm->slot / (float)slots_b;
    float wb = st->arm_rotation[rb-1] + alpha_b;
    float dr = wb - wa;
    while (dr >  PI_F) dr -= TWO_PI_F;
    while (dr < -PI_F) dr += TWO_PI_F;
    float T = pulse * RING_SPOKE_K * fixp_sinf(dr);
    net_torque[ra-1] += T;
    net_torque[rb-1] -= T;
    (void)prod; /* reserved for future per-spoke scaling */
}

void step_station_ring_dynamics(world_t *w, float dt) {
    /* Decay all module activity pulses linearly. Production code
     * sets the pulse to 1.0 each tick a producer actually consumes
     * input; here we age every module's pulse, so when production
     * stalls (hopper empty, output full) the spoke goes slack. */
    float decay = dt / RING_PULSE_LINGER_SEC;
    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        for (int m = 0; m < st->module_count; m++) {
            float p = st->modules[m].active_pulse - decay;
            st->modules[m].active_pulse = (p < 0.0f) ? 0.0f : p;
        }
    }

    for (int s = 0; s < MAX_STATIONS; s++) {
        station_t *st = &w->stations[s];
        if (!station_exists(st)) continue;

        /* All-passive ring dynamics (Slice 1.5a). Every ring is a
         * passive ring receiving torque from its spokes; per-ring
         * arm_speed[r] becomes a "drift bias" so a perfectly balanced
         * station still rotates instead of locking up. There is no
         * kinematic driver — passive rings balance against each other
         * naturally.
         *
         * Spoke set: every active producer contributes one spoke per
         * declared input commodity AND one spoke for its output
         * commodity (when one exists — SHIPYARD is exempt; output is a
         * physical scaffold body). Each spoke applies equal-and-opposite
         * spring torque to its two endpoints; spokes whose endpoints
         * sit on the same ring net to zero, which is correct. */
        float net_torque[STATION_NUM_RINGS] = {0};

        for (int m = 0; m < st->module_count; m++) {
            const station_module_t *prod = &st->modules[m];
            if (prod->scaffold) continue;
            float pulse = st->modules[m].active_pulse;
            if (pulse <= 0.0f) continue;

            int ra = (int)prod->ring;
            if (ra < 1 || ra > STATION_NUM_RINGS) continue;
            int slots_a = STATION_RING_SLOTS[ra];
            if (slots_a <= 0) continue;
            float alpha_a = TWO_PI_F * (float)prod->slot / (float)slots_a;
            float wa = st->arm_rotation[ra-1] + alpha_a;

            /* Input spokes — each declared input commodity. */
            module_inputs_t req = module_instance_required_inputs(prod);
            for (int i = 0; i < req.count; i++) {
                int hop = station_find_hopper_for(st, req.commodities[i]);
                apply_spoke_torque(st, prod, wa, ra, hop, pulse, net_torque);
            }
            /* Output spoke (Slice 1 — cargo-in-space schema). SHIPYARD
             * has no commodity output and is naturally skipped: its
             * module_instance_output() returns COMMODITY_COUNT, and
             * station_find_output_hopper_for_module returns -1. */
            apply_spoke_torque(st, prod, wa, ra,
                               station_find_output_hopper_for_module(st, prod),
                               pulse, net_torque);
        }

        /* Per-ring integrate: drift bias + drag, semi-implicit Euler. */
        for (int idx = 0; idx < STATION_NUM_RINGS && idx < MAX_ARMS; idx++) {
            float bias = st->arm_speed[idx] * RING_DRIVE_BIAS_K;
            float damp = RING_DRAG_MU * st->arm_omega[idx];
            float tau  = net_torque[idx] + bias - damp;

            st->arm_omega[idx] += (tau / RING_INERTIA_I) * dt;
            if (st->arm_omega[idx] >  RING_OMEGA_MAX) st->arm_omega[idx] =  RING_OMEGA_MAX;
            if (st->arm_omega[idx] < -RING_OMEGA_MAX) st->arm_omega[idx] = -RING_OMEGA_MAX;
            st->arm_rotation[idx] += st->arm_omega[idx] * dt;
            /* No 2π wrap — sin/cos are periodic in the renderer, and
             * wrapping server-side caused visible "snap-back" artifacts
             * for clients interpolating across snapshots that landed on
             * opposite sides of the wrap boundary. arm_rotation grows
             * unbounded; f32 precision holds for years of session time
             * at typical drift rates (~0.04 rad/s). */
        }
    }
}

static bool sim_tick_after(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}

static bool input_seq_after(uint16_t a, uint16_t b) {
    return (int16_t)(a - b) > 0;
}

static input_intent_t movement_intent_from_input(const input_intent_t *intent) {
    input_intent_t out = {0};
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

static void apply_movement_intent(server_player_t *sp,
                                  const input_intent_t *intent) {
    if (!sp || !intent) return;
    /* A short turn can end below the adaptive angle threshold. */
    if (sp->replication && sp->input.turn != 0.0f &&
        sp->input.turn != intent->turn)
        sp->replication->input_ack_state_valid = false;
    if (sp->replication && !sp->input.mine && intent->mine)
        sp->replication->world_players_cache.valid = false;
    sp->input.turn = intent->turn;
    sp->input.thrust = intent->thrust;
    sp->input.mine = intent->mine;
    sp->input.mining_target_hint = intent->mining_target_hint;
    sp->input.tractor_hold = intent->tractor_hold;
    sp->input.boost = intent->boost;
    sp->input.reverse_thrust = intent->reverse_thrust;
}

static void server_player_queue_movement_input_impl(server_player_t *sp,
                                                    const input_intent_t *intent,
                                                    uint16_t input_seq,
                                                    uint32_t apply_tick,
                                                    uint32_t client_sent_ms,
                                                    uint32_t server_recv_ms,
                                                    bool preserve_apply_tick) {
    if (!sp || !intent || apply_tick == 0) return;

    input_intent_t movement = movement_intent_from_input(intent);
    if (input_seq != 0) {
        if (sp->last_input_seq != 0 &&
            !input_seq_after(input_seq, sp->last_input_seq)) {
            return;
        }
        for (int i = 0; i < (int)sp->movement_queue_count; i++) {
            movement_input_cmd_t *cmd = &sp->movement_queue[i];
            if (cmd->input_seq == input_seq) {
                cmd->intent = movement;
                cmd->client_sent_ms = client_sent_ms;
                cmd->server_recv_ms = server_recv_ms;
                return;
            }
            if (cmd->input_seq != 0 &&
                !input_seq_after(input_seq, cmd->input_seq)) {
                return;
            }
        }
    }

    uint8_t count = sp->movement_queue_count;
    if (count >= PLAYER_MOVEMENT_QUEUE_CAP) {
        memmove(&sp->movement_queue[0], &sp->movement_queue[1],
                (PLAYER_MOVEMENT_QUEUE_CAP - 1) *
                    sizeof(sp->movement_queue[0]));
        count = PLAYER_MOVEMENT_QUEUE_CAP - 1;
        sp->movement_queue_count = count;
    }

    if (!preserve_apply_tick && input_seq != 0 && count > 0) {
        uint32_t last_tick = sp->movement_queue[count - 1].apply_tick;
        if (!sim_tick_after(apply_tick, last_tick)) {
            apply_tick = last_tick + 1u;
            if (apply_tick == 0) apply_tick = last_tick;
        }
    }

    int insert = (int)count;
    if (count > 0 &&
        sim_tick_after(sp->movement_queue[count - 1].apply_tick,
                       apply_tick)) {
        while (insert > 0 &&
               sim_tick_after(sp->movement_queue[insert - 1].apply_tick,
                              apply_tick)) {
            sp->movement_queue[insert] = sp->movement_queue[insert - 1];
            insert--;
        }
    }
    sp->movement_queue[insert] = (movement_input_cmd_t){
        .apply_tick = apply_tick,
        .input_seq = input_seq,
        .client_sent_ms = client_sent_ms,
        .server_recv_ms = server_recv_ms,
        .intent = movement,
    };
    sp->movement_queue_count = (uint8_t)(count + 1u);
}

void server_player_queue_movement_input(server_player_t *sp,
                                        const input_intent_t *intent,
                                        uint16_t input_seq,
                                        uint32_t apply_tick) {
    server_player_queue_movement_input_impl(sp, intent, input_seq, apply_tick,
                                            0, 0,
                                            false);
}

void server_player_queue_ticked_movement_input(server_player_t *sp,
                                               const input_intent_t *intent,
                                               uint16_t input_seq,
                                               uint32_t apply_tick) {
    server_player_queue_movement_input_impl(sp, intent, input_seq, apply_tick,
                                            0, 0,
                                            true);
}

static void server_player_queue_received_movement_input(
    server_player_t *sp,
    const input_intent_t *intent,
    uint16_t input_seq,
    uint32_t apply_tick,
    uint32_t client_sent_ms,
    uint32_t server_recv_ms,
    bool preserve_apply_tick) {
    server_player_queue_movement_input_impl(sp, intent, input_seq, apply_tick,
                                            client_sent_ms, server_recv_ms,
                                            preserve_apply_tick);
}

uint32_t server_input_apply_tick_for_world(const world_t *w,
                                           uint32_t client_tick) {
    if (!w) return 1u;
    const uint32_t max_future_ticks = NET_INPUT_APPLY_FUTURE_MAX_TICKS;
    uint32_t next_tick = w->tick + 1u;
    if (client_tick == 0 || !sim_tick_after(client_tick, w->tick))
        return next_tick;
    if (sim_tick_after(client_tick, w->tick + max_future_ticks))
        return w->tick + max_future_ticks;
    return client_tick;
}

void server_merge_one_shot_input(input_intent_t *dst,
                                 const input_intent_t *src) {
    if (!dst || !src) return;
    if (src->dock) {
        dst->dock = true;
        dst->interact = true;
    }
    if (src->launch) {
        dst->launch = true;
        dst->interact = true;
    }
    if (src->interact) dst->interact = true;
    if (src->service_sell) {
        dst->service_sell = true;
        dst->service_sell_only = src->service_sell_only;
        dst->service_sell_grade = src->service_sell_grade;
        dst->service_sell_one = src->service_sell_one;
    }
    if (src->service_repair) dst->service_repair = true;
    if (src->upgrade_mining) dst->upgrade_mining = true;
    if (src->upgrade_hold) dst->upgrade_hold = true;
    if (src->upgrade_tractor) dst->upgrade_tractor = true;
    if (src->place_outpost) {
        dst->place_outpost = true;
        dst->place_target_station = src->place_target_station;
        dst->place_target_ring = src->place_target_ring;
        dst->place_target_slot = src->place_target_slot;
    }
    if (src->buy_scaffold_kit) {
        dst->buy_scaffold_kit = true;
        dst->scaffold_kit_module = src->scaffold_kit_module;
    }
    if (src->commission_ship) {
        dst->commission_ship = true;
        dst->commission_hull_class = src->commission_hull_class;
    }
    if (src->buy_product) {
        dst->buy_product = true;
        dst->buy_commodity = src->buy_commodity;
        dst->buy_grade = src->buy_grade;
        dst->buy_station_pod = src->buy_station_pod;
        dst->buy_station_pod_index = src->buy_station_pod_index;
    }
    if (src->hail) dst->hail = true;
    if (src->release_tow) dst->release_tow = true;
    if (src->reset) dst->reset = true;
    if (src->toggle_autopilot) dst->toggle_autopilot = true;
}

static void server_input_intent_wire_defaults(input_intent_t *intent) {
    if (!intent) return;
    memset(intent, 0, sizeof(*intent));
    intent->mining_target_hint = -1;
    intent->buy_grade = MINING_GRADE_COUNT;
    intent->service_sell_only = COMMODITY_COUNT;
    intent->service_sell_grade = MINING_GRADE_COUNT;
}

bool server_dispatch_input_message(world_t *w, int player_idx,
                                   const uint8_t *data, int len,
                                   uint32_t server_recv_ms,
                                   server_input_dispatch_result_t *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
        out->station_identity_dirty = -1;
    }
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS ||
        !data || len < 4) {
        return false;
    }

    server_player_t *sp = &w->players[player_idx];
    if (!server_player_is_gameplay_ready(sp)) return false;

    const uint8_t *input_data = data;
    uint8_t input_copy[NET_INPUT_MSG_SIZE];
    int input_len = len;
    uint8_t original_action = (len >= 3) ? data[2] : NET_ACTION_NONE;
    uint8_t effective_action = original_action;
    uint16_t input_seq = (len >= 10)
        ? (uint16_t)data[8] | ((uint16_t)data[9] << 8)
        : 0;
    uint16_t action_id = 0;
    uint8_t ack_status = 0;
    uint32_t client_tick = input_client_tick(data, len);
    uint32_t client_sent_ms = input_client_sent_ms(data, len);
    bool rejected_unsigned_action = false;

    if (effective_action != NET_ACTION_NONE && sp->pubkey_set) {
        rejected_unsigned_action = true;
        ack_status = NET_ACTION_ACK_REJECTED;
        size_t copy_len = (size_t)len;
        if (copy_len > sizeof(input_copy)) copy_len = sizeof(input_copy);
        memcpy(input_copy, data, copy_len);
        input_copy[2] = NET_ACTION_NONE;
        input_data = input_copy;
        input_len = (int)copy_len;
        effective_action = NET_ACTION_NONE;
        if (len >= 14) action_id = input_action_id(data, len);
    } else if (len >= 14 && effective_action != NET_ACTION_NONE) {
        action_id = input_action_id(data, len);
        if (action_id != 0 && sp->last_input_action_id_valid &&
            sp->last_input_action_id == action_id) {
            ack_status = NET_ACTION_ACK_DUPLICATE;
            size_t copy_len = (size_t)len;
            if (copy_len > sizeof(input_copy)) copy_len = sizeof(input_copy);
            memcpy(input_copy, data, copy_len);
            input_copy[2] = NET_ACTION_NONE;
            input_data = input_copy;
            input_len = (int)copy_len;
            effective_action = NET_ACTION_NONE;
        } else if (action_id != 0) {
            sp->last_input_action_id = action_id;
            sp->last_input_action_id_valid = true;
            ack_status = NET_ACTION_ACK_RECEIVED;
        }
    }

    input_intent_t parsed;
    server_input_intent_wire_defaults(&parsed);
    parse_input(input_data, input_len, &parsed);
    uint32_t apply_tick = server_input_apply_tick_for_world(w, client_tick);
    server_player_queue_received_movement_input(
        sp, &parsed, input_seq, apply_tick, client_sent_ms, server_recv_ms,
        client_tick != 0);

    int station_dirty = -1;
    if ((effective_action >= NET_ACTION_BUY_SCAFFOLD_TYPED &&
         effective_action < NET_ACTION_BUY_SCAFFOLD_TYPED + MODULE_COUNT) ||
        effective_action == NET_ACTION_BUY_SCAFFOLD) {
        int s = sp->current_station;
        if (s >= 0 && s < MAX_STATIONS) station_dirty = s;
    }

    if (out) {
        out->intent = parsed;
        out->action = original_action;
        out->ack_status = ack_status;
        out->action_id = action_id;
        out->input_seq = input_seq;
        out->client_tick = client_tick;
        out->apply_tick = apply_tick;
        out->rejected_unsigned_action = rejected_unsigned_action;
        out->force_authoritative_resync =
            ack_status == NET_ACTION_ACK_REJECTED &&
            original_action != NET_ACTION_NONE &&
            (action_id != 0 || sp->pubkey_set);
        out->station_identity_dirty = station_dirty;
    }
    return true;
}

uint16_t server_signed_action_payload_id(const uint8_t *payload,
                                         uint16_t payload_len,
                                         uint16_t fixed_len) {
    if (!payload || payload_len < (uint16_t)(fixed_len + 2u)) return 0;
    return read_u16_le(&payload[fixed_len]);
}

bool server_parse_signed_input_action_payload(const uint8_t *payload,
                                              uint16_t payload_len,
                                              input_intent_t *out_intent,
                                              uint16_t *out_action_id,
                                              uint8_t *out_action) {
    if (out_action_id) *out_action_id = 0;
    if (out_action) *out_action = NET_ACTION_NONE;
    if (out_intent) server_input_intent_wire_defaults(out_intent);
    if (!payload || payload_len < 5) return false;

    uint8_t action = payload[0];
    uint16_t action_id = (payload_len >= 7) ? read_u16_le(&payload[5]) : 0;
    uint8_t buf[8] = {
        NET_MSG_INPUT,
        0,
        action,
        0xFF,
        payload[1],
        payload[2],
        payload[3],
        payload[4],
    };
    input_intent_t parsed;
    server_input_intent_wire_defaults(&parsed);
    parse_input(buf, (int)sizeof(buf), &parsed);

    if (out_intent) *out_intent = parsed;
    if (out_action_id) *out_action_id = action_id;
    if (out_action) *out_action = action;
    return true;
}

bool server_apply_signed_plan_payload(server_player_t *sp,
                                      const uint8_t *payload,
                                      uint16_t payload_len) {
    if (!sp || !payload) return false;
    if (payload_len != NET_PLAN_MSG_SIZE - 1) return false;
    uint8_t buf[NET_PLAN_MSG_SIZE];
    buf[0] = NET_MSG_PLAN;
    memcpy(&buf[1], payload, NET_PLAN_MSG_SIZE - 1);
    parse_plan(buf, NET_PLAN_MSG_SIZE, &sp->input);
    return true;
}

static void server_dispatch_receipt_chain(
    server_receipt_chain_sink_fn sink,
    void *user,
    const cargo_receipt_chain_t *chain) {
    if (sink && chain && chain->len > 0 &&
        chain->len <= CARGO_RECEIPT_CHAIN_MAX_LEN) {
        sink(user, chain);
    }
}

static uint8_t cargo_pod_present_reject_reason(
    cargo_pod_present_result_t result) {
    switch (result) {
    case CARGO_POD_PRESENT_REJECT_IDENTITY:
        return ORDER_REJECT_POD_PRESENT_IDENTITY;
    case CARGO_POD_PRESENT_REJECT_NOT_DOCKED:
    case CARGO_POD_PRESENT_REJECT_NOT_CARRIED:
        return ORDER_REJECT_POD_PRESENT_NOT_CARRIED;
    case CARGO_POD_PRESENT_REJECT_STALE:
    case CARGO_POD_PRESENT_REJECT_BAD_ARGS:
        return ORDER_REJECT_POD_PRESENT_STALE;
    case CARGO_POD_PRESENT_REJECT_CUSTODY:
        return ORDER_REJECT_POD_PRESENT_CUSTODY;
    case CARGO_POD_PRESENT_REJECT_WRONG_ORIGIN:
        return ORDER_REJECT_POD_PRESENT_WRONG_ORIGIN;
    case CARGO_POD_PRESENT_REJECT_TRUST:
        return ORDER_REJECT_POD_PRESENT_UNTRUSTED;
    case CARGO_POD_PRESENT_REJECT_STORAGE:
        return ORDER_REJECT_POD_PRESENT_STORAGE;
    case CARGO_POD_PRESENT_REJECT_LOG:
        return ORDER_REJECT_POD_PRESENT_LOG;
    case CARGO_POD_PRESENT_OK:
    default:
        return ORDER_REJECT_GENERIC;
    }
}

static cargo_pod_present_result_t cargo_pod_present_reject(
    world_t *w,
    server_player_t *sp,
    cargo_pod_present_result_t result) {
    if (w && sp && result != CARGO_POD_PRESENT_OK) {
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_ORDER_REJECTED,
            .player_id = sp->id,
            .order_rejected = {
                .reason = cargo_pod_present_reject_reason(result),
            },
        });
    }
    return result;
}

bool server_cargo_pod_selection_token(
    world_t *w, int pod_idx, uint8_t out[32]) {
    static const uint8_t domain[] = "signal/pod-present-token/v1";
    if (!out) return false;
    memset(out, 0, 32);
    if (!w || pod_idx < 0 || pod_idx >= MAX_CARGO_PODS)
        return false;

    uint8_t content_digest[32];
    if (!cargo_pod_selection_digest(
            &w->cargo_pods[pod_idx], content_digest)) {
        return false;
    }
    entity_ref_t ref = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    if (entity_ref_is_none(ref)) return false;

    uint8_t ref_wire[7] = {0};
    ref_wire[0] = ref.kind;
    write_u16_le(&ref_wire[1], (uint16_t)ref.index);
    write_u16_le(&ref_wire[3], (uint16_t)ref.part);
    write_u16_le(&ref_wire[5], ref.generation);
    sha256_ctx_t hash;
    sha256_init(&hash);
    sha256_update(&hash, domain, sizeof(domain) - 1u);
    sha256_update(&hash, ref_wire, sizeof(ref_wire));
    sha256_update(&hash, content_digest, sizeof(content_digest));
    sha256_final(&hash, out);
    return true;
}

cargo_pod_present_result_t server_present_towed_pod(
    world_t *w,
    int player_idx,
    uint8_t pod_idx,
    const uint8_t selection_digest[32],
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    uint16_t *out_moved) {
    static const uint8_t zero32[32] = {0};
    if (out_moved) *out_moved = 0;
    if (!w || !selection_digest || player_idx < 0 ||
        player_idx >= MAX_PLAYERS || pod_idx >= MAX_CARGO_PODS) {
        return CARGO_POD_PRESENT_REJECT_BAD_ARGS;
    }

    server_player_t *sp = &w->players[player_idx];
    uint8_t player_pubkey[32];
    if (!server_player_copy_verified_pubkey(sp, player_pubkey)) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_IDENTITY);
    }
    if (!sp->ship || !sp->docked || sp->current_station < 0 ||
        sp->current_station >= w->station_count ||
        sp->current_station >= MAX_STATIONS ||
        !station_exists(&w->stations[sp->current_station])) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_NOT_DOCKED);
    }

    cargo_pod_t *pod = &w->cargo_pods[pod_idx];
    uint8_t current_token[32];
    if (!server_cargo_pod_selection_token(
            w, pod_idx, current_token) ||
        memcmp(current_token, selection_digest,
               sizeof(current_token)) != 0) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_STALE);
    }

    entity_ref_t target = world_entity_ref_for_slot(
        w, ENTITY_KIND_CARGO_POD, pod_idx, -1);
    const tow_link_t *tow =
        world_tow_link_for_target_const(w, target);
    bool projected_on_ship = false;
    for (int i = 0; i < sp->ship->towed_pod_count && i < 10; i++) {
        if (sp->ship->towed_pods[i] == (int16_t)pod_idx) {
            projected_on_ship = true;
            break;
        }
    }
    if (!pod->active || !tow || !projected_on_ship ||
        !entity_ref_equal(tow->source, sp->ship_ref) ||
        tow->profile != TOW_PROFILE_SHIP_POD ||
        tow->state != TOW_LINK_HELD ||
        cargo_pod_player_tractor(pod) != player_idx ||
        !cargo_pod_player_projection_authorized(
            w, pod, player_idx)) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_NOT_CARRIED);
    }
    if (pod->shipment_id != 0 ||
        (pod->custody_station != 0 &&
         pod->custody_station !=
             (uint8_t)(sp->current_station + 1))) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
    }
    if (!cargo_pod_has_exact_manifest(pod, pod->commodity)) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
    }

    station_t *station = &w->stations[sp->current_station];
    bool include_trade =
        pod->custody_station == (uint8_t)(sp->current_station + 1);
    if (!cargo_pod_custody_charge_anchor_valid(pod)) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
    }
    uint16_t max_units = include_trade
        ? (uint16_t)(CHAIN_LOG_BATCH_MAX_EVENTS / 2u)
        : (uint16_t)CHAIN_LOG_BATCH_MAX_EVENTS;
    uint16_t moved = pod->manifest_count < max_units
        ? pod->manifest_count : max_units;
    size_t event_count = (size_t)moved * (include_trade ? 2u : 1u);
    if (moved == 0 || event_count == 0 ||
        station->chain_event_count >
            UINT64_MAX - (uint64_t)event_count) {
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_LOG);
    }

    int64_t charge_total = 0;
    uint16_t charge_unit_count = 0;
    uint16_t charge_units_processed = 0;
    int64_t total_cost = 0;
    if (include_trade) {
        if (pod->custody_charge_total > 0) {
            charge_total = pod->custody_charge_total;
            charge_unit_count = pod->custody_charge_unit_count;
            charge_units_processed =
                pod->custody_charge_units_processed;
        } else {
            float quoted =
                station_market_pod_sell_quote(station, pod);
            if (!isfinite(quoted) ||
                quoted <= FLOAT_EPSILON ||
                quoted > LEDGER_FLOAT_LIMIT) {
                return cargo_pod_present_reject(
                    w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
            }
            charge_total = (int64_t)llroundf(quoted);
            charge_unit_count = pod->manifest_count;
            if (charge_total <= 0) {
                return cargo_pod_present_reject(
                    w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
            }
        }
        if (charge_total > (int64_t)LEDGER_FLOAT_LIMIT ||
            !cargo_pod_custody_charge_range(
                charge_total, charge_unit_count,
                charge_units_processed, moved, &total_cost)) {
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_CUSTODY);
        }
    }

    /*
     * Trust is a property of the selected pod, not merely the prefix that
     * fits in this append batch. Preflight every remaining identity before
     * staging the bounded prefix so a bad tail can never commit good-looking
     * rows ahead of it. The same pass also prevents a pod-internal duplicate,
     * or an identity the ship already carries, from minting a second bearer
     * record.
     */
    for (uint16_t i = 0; i < pod->manifest_count; i++) {
        const cargo_unit_t *unit = &pod->manifest_units[i];
        if (unit->origin_station !=
            (uint8_t)sp->current_station) {
            return cargo_pod_present_reject(
                w, sp,
                CARGO_POD_PRESENT_REJECT_WRONG_ORIGIN);
        }
        if (memcmp(unit->pub, zero32, sizeof(zero32)) == 0 ||
            manifest_find(&sp->ship->manifest, unit->pub) >= 0) {
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_TRUST);
        }
        for (uint16_t prior = 0; prior < i; prior++) {
            if (memcmp(
                    unit->pub,
                    pod->manifest_units[prior].pub,
                    sizeof(unit->pub)) == 0) {
                return cargo_pod_present_reject(
                    w, sp,
                    CARGO_POD_PRESENT_REJECT_TRUST);
            }
        }

        cargo_receipt_station_evaluation_t evaluated =
            cargo_receipt_evaluate_at_station(
                w, sp->current_station, unit, NULL);
        if (!evaluated.accepted ||
            !evaluated.local_origin_without_receipt ||
            evaluated.origin_station != sp->current_station) {
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_TRUST);
        }
        cargo_receipt_transfer_link_t link =
            cargo_receipt_prepare_transfer_link(
                station, station->station_pubkey,
                unit->pub, NULL);
        if (link.status !=
            CARGO_RECEIPT_TRANSFER_LINK_READY) {
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_TRUST);
        }
    }

    cargo_store_t staged_ship = {0};
    if (!ship_get_receipts_const(sp->ship) ||
        !cargo_store_clone(&staged_ship, &sp->ship->cargo_store)) {
        cargo_store_cleanup(&staged_ship);
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_STORAGE);
    }

    chain_payload_transfer_t
        transfers[CHAIN_LOG_BATCH_MAX_EVENTS];
    chain_payload_trade_t
        trades[CHAIN_LOG_BATCH_MAX_EVENTS / 2u];
    chain_log_batch_event_t
        events[CHAIN_LOG_BATCH_MAX_EVENTS];
    cargo_receipt_t receipts[CHAIN_LOG_BATCH_MAX_EVENTS];
    memset(transfers, 0, sizeof(transfers));
    memset(trades, 0, sizeof(trades));
    memset(events, 0, sizeof(events));
    memset(receipts, 0, sizeof(receipts));

    uint64_t first_event_id = station->chain_event_count + 1u;
    uint64_t epoch = (uint64_t)(w->time * 120.0);
    for (uint16_t i = 0; i < moved; i++) {
        const cargo_unit_t *unit = &pod->manifest_units[i];
        cargo_receipt_transfer_link_t link =
            cargo_receipt_prepare_transfer_link(
                station, station->station_pubkey, unit->pub, NULL);
        if (link.status != CARGO_RECEIPT_TRANSFER_LINK_READY) {
            cargo_store_cleanup(&staged_ship);
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_TRUST);
        }

        size_t transfer_offset =
            (size_t)i * (include_trade ? 2u : 1u);
        uint64_t transfer_event_id =
            first_event_id + (uint64_t)transfer_offset;
        if (!cargo_receipt_issue(
                station, epoch, transfer_event_id, unit->pub,
                player_pubkey, link.prev_receipt_hash, &receipts[i])) {
            cargo_store_cleanup(&staged_ship);
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_LOG);
        }
        cargo_receipt_chain_t outgoing = {0};
        outgoing.len = 1;
        outgoing.links[0] = receipts[i];
        if (!cargo_store_push_with_chain(
                &staged_ship, unit, &outgoing)) {
            cargo_store_cleanup(&staged_ship);
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_STORAGE);
        }

        memcpy(transfers[i].from_pubkey,
               station->station_pubkey, 32);
        memcpy(transfers[i].to_pubkey, player_pubkey, 32);
        memcpy(transfers[i].cargo_pub, unit->pub, 32);
        transfers[i].kind = unit->kind;
        events[transfer_offset] = (chain_log_batch_event_t){
            .type = CHAIN_EVT_TRANSFER,
            .payload = &transfers[i],
            .payload_len = (uint16_t)sizeof(transfers[i]),
        };
        if (include_trade) {
            uint16_t original_ordinal =
                (uint16_t)(charge_units_processed + i);
            int64_t each =
                charge_total / (int64_t)charge_unit_count;
            if ((int64_t)original_ordinal <
                charge_total % (int64_t)charge_unit_count) {
                each++;
            }
            trades[i].transfer_event_id = transfer_event_id;
            trades[i].ledger_delta_signed = -each;
            memcpy(trades[i].ledger_pubkey, player_pubkey, 32);
            events[transfer_offset + 1u] =
                (chain_log_batch_event_t){
                    .type = CHAIN_EVT_TRADE,
                    .payload = &trades[i],
                    .payload_len =
                        (uint16_t)sizeof(trades[i]),
                };
        }
    }

    station_t staged_ledger = {0};
    ship_t staged_ship_stats = {0};
    if (include_trade) {
        staged_ledger.ledger_count = station->ledger_count;
        memcpy(staged_ledger.ledger, station->ledger,
               sizeof(station->ledger));
        staged_ship_stats.stat_credits_spent =
            sp->ship->stat_credits_spent;
        float before = ledger_balance_by_pubkey(
            &staged_ledger, player_pubkey);
        ledger_force_debit_by_pubkey(
            &staged_ledger, player_pubkey, (float)total_cost,
            &staged_ship_stats);
        float after = ledger_balance_by_pubkey(
            &staged_ledger, player_pubkey);
        if (fabsf((after - before) + (float)total_cost) > 0.001f) {
            cargo_store_cleanup(&staged_ship);
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_STORAGE);
        }
    }

    cargo_pod_t staged_pod = *pod;
    uint16_t remaining =
        (uint16_t)(staged_pod.manifest_count - moved);
    if (remaining > 0) {
        memmove(staged_pod.manifest_units,
                &staged_pod.manifest_units[moved],
                (size_t)remaining *
                    sizeof(staged_pod.manifest_units[0]));
    }
    memset(&staged_pod.manifest_units[remaining], 0,
           (size_t)moved * sizeof(staged_pod.manifest_units[0]));
    staged_pod.manifest_count = remaining;
    staged_pod.quantity = remaining;
    if (include_trade && remaining > 0) {
        staged_pod.custody_charge_total = charge_total;
        staged_pod.custody_charge_unit_count =
            charge_unit_count;
        staged_pod.custody_charge_units_processed =
            (uint16_t)(charge_units_processed + moved);
        if (!cargo_pod_ordered_manifest_digest(
                &staged_pod,
                staged_pod.custody_charge_manifest_digest)) {
            cargo_store_cleanup(&staged_ship);
            return cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_STORAGE);
        }
    }
    if (remaining == 0 &&
        !cargo_pod_fold_shell_to_frame(&staged_pod)) {
        memset(&staged_pod, 0, sizeof(staged_pod));
    }

    chain_log_append_result_t appended =
        chain_log_emit_batch(w, station, events, event_count);
    if (appended.status != CHAIN_LOG_APPEND_OK ||
        appended.event_count != (uint16_t)event_count ||
        appended.first_event_id != first_event_id ||
        appended.last_event_id !=
            first_event_id + (uint64_t)event_count - 1u) {
        cargo_store_cleanup(&staged_ship);
        return cargo_pod_present_reject(
            w, sp, CARGO_POD_PRESENT_REJECT_LOG);
    }

    commodity_t presented_commodity = pod->commodity;
    mining_grade_t presented_grade =
        cargo_pod_manifest_best_grade(pod);
    cargo_store_cleanup(&sp->ship->cargo_store);
    sp->ship->cargo_store = staged_ship;
    memset(&staged_ship, 0, sizeof(staged_ship));
    if (include_trade) {
        station->ledger_count = staged_ledger.ledger_count;
        memcpy(station->ledger, staged_ledger.ledger,
               sizeof(station->ledger));
        sp->ship->stat_credits_spent =
            staged_ship_stats.stat_credits_spent;
    }
    if (!staged_pod.active) {
        world_cargo_pod_clear_tractor(w, pod_idx);
    }
    w->cargo_pods[pod_idx] = staged_pod;
    if (!staged_pod.active)
        w->cargo_pod_generation_live[pod_idx] = false;
    ship_finished_sync(sp->ship, presented_commodity);

    if (include_trade) {
        emit_event(w, (sim_event_t){
            .type = SIM_EVENT_BUY,
            .player_id = sp->id,
            .buy = {
                .station = sp->current_station,
                .commodity = (uint8_t)presented_commodity,
                .grade = (uint8_t)presented_grade,
                .cost = (int)total_cost,
                .quantity = moved,
            },
        });
    }
    for (uint16_t i = 0; i < moved; i++) {
        cargo_receipt_chain_t outgoing = {0};
        outgoing.len = 1;
        outgoing.links[0] = receipts[i];
        server_dispatch_receipt_chain(
            receipt_sink, receipt_user, &outgoing);
    }
    if (out_moved) *out_moved = moved;
    return CARGO_POD_PRESENT_OK;
}

static void server_dispatch_buy_named_ingot(
    world_t *w,
    server_player_t *sp,
    int pid,
    const uint8_t pubkey[32],
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user) {
    if (!w || !sp || !pubkey || !sp->docked) return;
    int sidx = sp->current_station;
    if (sidx < 0 || sidx >= MAX_STATIONS) return;
    uint8_t player_identity[32];
    if (!server_player_copy_verified_pubkey(
            sp, player_identity)) {
        return;
    }
    station_t *st = &w->stations[sidx];
    ship_t *ship = sp->ship;
    int slot = manifest_find(&st->manifest, pubkey);
    if (slot < 0) return;
    cargo_unit_t *src = &st->manifest.units[slot];
    if ((cargo_kind_t)src->kind != CARGO_KIND_INGOT) return;
    if ((ingot_prefix_t)src->prefix_class == INGOT_PREFIX_ANONYMOUS)
        return;

    int price = (int)lroundf(station_sell_price_unit(st, src));
    if (price <= 0) return;
    if (!station_manifest_bootstrap(st) || !ship_manifest_bootstrap(ship))
        return;

    ship_receipts_t *station_receipts = station_get_receipts(st);
    cargo_receipt_chain_t station_chain = {0};
    if (station_receipts && slot < (int)station_receipts->count)
        station_chain = station_receipts->chains[slot];
    if (station_chain.len >= CARGO_RECEIPT_CHAIN_MAX_LEN) return;
    cargo_unit_t copy = *src;
    uint8_t ledger_key[32];
    memcpy(ledger_key, player_identity, sizeof(ledger_key));
    cargo_receipt_prepared_transfer_t prepared =
        cargo_receipt_prepare_transfer(
            w, sidx, st->station_pubkey, player_identity,
            &copy, &station_chain, true, -(int64_t)price,
            ledger_key);
    if (prepared.link_status != CARGO_RECEIPT_TRANSFER_LINK_READY ||
        prepared.preflight_status != CHAIN_LOG_APPEND_OK) {
        return;
    }

    cargo_receipt_chain_t outgoing_chain = station_chain;
    outgoing_chain.links[outgoing_chain.len++] = prepared.receipt;

    cargo_store_t staged_station = {0};
    cargo_store_t staged_ship = {0};
    if (!cargo_store_clone(&staged_station, &st->cargo_store) ||
        !cargo_store_clone(&staged_ship, &ship->cargo_store)) {
        cargo_store_cleanup(&staged_station);
        cargo_store_cleanup(&staged_ship);
        return;
    }
    cargo_unit_t staged_copy = {0};
    cargo_receipt_chain_t staged_incoming = {0};
    if (!cargo_store_remove_with_chain(
            &staged_station, (uint16_t)slot,
            &staged_copy, &staged_incoming) ||
        memcmp(&staged_copy, &copy, sizeof(copy)) != 0 ||
        memcmp(&staged_incoming, &station_chain,
               sizeof(station_chain)) != 0 ||
        !cargo_store_push_with_chain(
            &staged_ship, &copy, &outgoing_chain)) {
        cargo_store_cleanup(&staged_station);
        cargo_store_cleanup(&staged_ship);
        return;
    }

    station_t staged_ledger = {0};
    staged_ledger.ledger_count = st->ledger_count;
    memcpy(staged_ledger.ledger, st->ledger, sizeof(st->ledger));
    ship_t staged_ship_stats = {0};
    staged_ship_stats.stat_credits_spent = ship->stat_credits_spent;
    bool spent = server_player_can_use_pubkey_persistence(sp)
        ? ledger_spend_by_pubkey(
              &staged_ledger, sp->pubkey, (float)price,
              &staged_ship_stats)
        : ledger_spend(
              &staged_ledger, sp->session_token, (float)price,
              &staged_ship_stats);
    if (!spent) {
        cargo_store_cleanup(&staged_station);
        cargo_store_cleanup(&staged_ship);
        return;
    }

    chain_log_append_result_t appended =
        cargo_receipt_commit_prepared_transfer(w, &prepared);
    if (appended.status != CHAIN_LOG_APPEND_OK) {
        cargo_store_cleanup(&staged_station);
        cargo_store_cleanup(&staged_ship);
        return;
    }

    cargo_store_cleanup(&st->cargo_store);
    st->cargo_store = staged_station;
    memset(&staged_station, 0, sizeof(staged_station));
    cargo_store_cleanup(&ship->cargo_store);
    ship->cargo_store = staged_ship;
    memset(&staged_ship, 0, sizeof(staged_ship));
    st->ledger_count = staged_ledger.ledger_count;
    memcpy(st->ledger, staged_ledger.ledger, sizeof(st->ledger));
    ship->stat_credits_spent = staged_ship_stats.stat_credits_spent;
    st->manifest_dirty = true;
    server_dispatch_receipt_chain(
        receipt_sink, receipt_user, &outgoing_chain);

    char cs[12];
    mining_render_callsign(copy.pub, cs);
    char msg[96];
    snprintf(msg, sizeof(msg), "%s purchased %s for %d",
             sp->callsign, cs, price);
    signal_channel_post(w, sidx, msg, "");
    (void)pid;
}

static void server_dispatch_deliver_named_ingot(
    world_t *w,
    server_player_t *sp,
    int pid,
    uint8_t target,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user) {
    if (!w || !sp || !sp->docked) return;
    int sidx = sp->current_station;
    if (sidx < 0 || sidx >= MAX_STATIONS) return;
    uint8_t player_identity[32];
    if (!server_player_copy_verified_pubkey(
            sp, player_identity)) {
        return;
    }
    station_t *st = &w->stations[sidx];
    ship_t *ship = sp->ship;
    int hidx = -1;
    int seen = 0;
    for (uint16_t u = 0; u < ship->manifest.count; u++) {
        const cargo_unit_t *cu = &ship->manifest.units[u];
        if ((cargo_kind_t)cu->kind != CARGO_KIND_INGOT) continue;
        if ((ingot_prefix_t)cu->prefix_class == INGOT_PREFIX_ANONYMOUS)
            continue;
        if (seen == target) { hidx = (int)u; break; }
        seen++;
    }
    if (hidx < 0) return;

    cargo_unit_t copy = ship->manifest.units[hidx];
    cargo_receipt_chain_t attached_chain = {0};
    ship_receipts_t *rcpts = ship_get_receipts(ship);
    if (rcpts && hidx < (int)rcpts->count) {
        const cargo_receipt_chain_t *attached = &rcpts->chains[hidx];
        attached_chain = *attached;
    }
    if (attached_chain.len >= CARGO_RECEIPT_CHAIN_MAX_LEN) {
        printf("[server] receipt_chain_cap_exceeded: deliver from player %d\n",
               pid);
        return;
    }

    float delivery_f = station_buy_price_unit(st, &copy);
    float floor_f = (float)INGOT_DELIVERY_CREDIT;
    if (delivery_f < floor_f) delivery_f = floor_f;
    int delivery_int = (int)lroundf(delivery_f);
    uint8_t ledger_key[32];
    memcpy(ledger_key, player_identity, sizeof(ledger_key));
    cargo_receipt_prepared_transfer_t prepared =
        cargo_receipt_prepare_transfer(
            w, sidx, player_identity, st->station_pubkey,
            &copy, &attached_chain, true, (int64_t)delivery_int,
            ledger_key);
    if (prepared.link_status != CARGO_RECEIPT_TRANSFER_LINK_READY ||
        prepared.preflight_status != CHAIN_LOG_APPEND_OK) {
        return;
    }

    cargo_receipt_chain_t station_chain = attached_chain;
    station_chain.links[station_chain.len++] = prepared.receipt;
    cargo_store_t staged_ship = {0};
    cargo_store_t staged_station = {0};
    if (!cargo_store_clone(&staged_ship, &ship->cargo_store) ||
        !cargo_store_clone(&staged_station, &st->cargo_store)) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return;
    }
    cargo_unit_t staged_copy = {0};
    cargo_receipt_chain_t staged_incoming = {0};
    cargo_unit_t evicted = {0};
    bool evicted_named = false;
    if (!cargo_store_remove_with_chain(
            &staged_ship, (uint16_t)hidx,
            &staged_copy, &staged_incoming) ||
        memcmp(&staged_copy, &copy, sizeof(copy)) != 0 ||
        memcmp(&staged_incoming, &attached_chain,
               sizeof(attached_chain)) != 0) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return;
    }
    if (staged_station.manifest.count >=
        staged_station.manifest.cap) {
        if (!cargo_store_remove_with_chain(
                &staged_station, 0, &evicted, NULL)) {
            cargo_store_cleanup(&staged_ship);
            cargo_store_cleanup(&staged_station);
            return;
        }
        evicted_named =
            (ingot_prefix_t)evicted.prefix_class !=
            INGOT_PREFIX_ANONYMOUS;
    }
    if (!cargo_store_push_with_chain(
            &staged_station, &copy, &station_chain)) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return;
    }

    station_t staged_ledger = {0};
    staged_ledger.ledger_count = st->ledger_count;
    memcpy(staged_ledger.ledger, st->ledger, sizeof(st->ledger));
    if (server_player_can_use_pubkey_persistence(sp)) {
        ledger_credit_supply_by_pubkey(
            &staged_ledger, sp->pubkey, (float)delivery_int);
    } else {
        ledger_credit_supply(
            &staged_ledger, sp->session_token, (float)delivery_int);
    }

    chain_log_append_result_t appended =
        cargo_receipt_commit_prepared_transfer(w, &prepared);
    if (appended.status != CHAIN_LOG_APPEND_OK) {
        cargo_store_cleanup(&staged_ship);
        cargo_store_cleanup(&staged_station);
        return;
    }

    cargo_store_cleanup(&ship->cargo_store);
    ship->cargo_store = staged_ship;
    memset(&staged_ship, 0, sizeof(staged_ship));
    cargo_store_cleanup(&st->cargo_store);
    st->cargo_store = staged_station;
    memset(&staged_station, 0, sizeof(staged_station));
    st->ledger_count = staged_ledger.ledger_count;
    memcpy(st->ledger, staged_ledger.ledger, sizeof(st->ledger));
    st->manifest_dirty = true;
    server_dispatch_receipt_chain(
        receipt_sink, receipt_user, &station_chain);
    if (evicted_named) {
        char ev_cs[12];
        mining_render_callsign(evicted.pub, ev_cs);
        char ev_msg[96];
        snprintf(ev_msg, sizeof(ev_msg),
                 "stockpile full - voided %s", ev_cs);
        signal_channel_post(w, sidx, ev_msg, "");
    }

    char cs[12];
    mining_render_callsign(copy.pub, cs);
    char msg[96];
    snprintf(msg, sizeof(msg), "%s delivered %s", sp->callsign, cs);
    signal_channel_post(w, sidx, msg, "");
}

bool server_dispatch_legacy_plan_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_unsigned_dispatch_result_t *out) {
    if (out) out->rejected_unsigned_action = false;
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];
    if (sp->pubkey_set) {
        if (out) out->rejected_unsigned_action = true;
        return true;
    }
    parse_plan(data, len, &sp->input);
    return true;
}

bool server_dispatch_legacy_buy_ingot_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_legacy_cargo_dispatch_result_t *out) {
    if (out) out->rejected_unsigned_action = false;
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];
    if (sp->pubkey_set) {
        if (out) out->rejected_unsigned_action = true;
        return true;
    }
    if (len >= 33) {
        server_dispatch_buy_named_ingot(w, sp, player_idx, &data[1],
                                        receipt_sink, receipt_user);
    }
    return true;
}

bool server_dispatch_legacy_deliver_ingot_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_legacy_cargo_dispatch_result_t *out) {
    if (out) out->rejected_unsigned_action = false;
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];
    if (sp->pubkey_set) {
        if (out) out->rejected_unsigned_action = true;
        return true;
    }
    if (len >= 2) {
        server_dispatch_deliver_named_ingot(w, sp, player_idx, data[1],
                                            receipt_sink, receipt_user);
    }
    return true;
}

bool server_dispatch_receipt_presentation_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_receipt_presentation_dispatch_result_t *out) {
    if (out) {
        out->evaluated = false;
        out->result = CARGO_RECEIPT_PRESENT_REJECT_BAD_ARGS;
    }
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    if (len < 35) return true;

    const uint8_t *cargo_pub = &data[1];
    uint16_t chain_len = read_u16_le(&data[33]);
    size_t expected = 35u + (size_t)chain_len * CARGO_RECEIPT_SIZE;
    if (chain_len == 0 || chain_len > CARGO_RECEIPT_CHAIN_MAX_LEN)
        return true;
    if ((size_t)len < expected) return true;

    cargo_receipt_t chain[CARGO_RECEIPT_CHAIN_MAX_LEN];
    for (uint16_t i = 0; i < chain_len; i++) {
        const uint8_t *p = &data[35u + (size_t)i * CARGO_RECEIPT_SIZE];
        (void)cargo_receipt_unpack(p, &chain[i]);
    }

    server_player_t *sp = &w->players[player_idx];
    cargo_receipt_present_result_t result =
        CARGO_RECEIPT_PRESENT_REJECT_TRUST;
    if (sp->docked && sp->current_station >= 0 &&
        sp->current_station < w->station_count &&
        sp->current_station < MAX_STATIONS) {
        result = cargo_receipt_present_to_ship(
            w, sp->current_station, sp, cargo_pub,
            chain, (uint8_t)chain_len);
    }
    if (out) {
        out->evaluated = true;
        out->result = result;
    }
    return true;
}

bool server_dispatch_fracture_claim_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_unsigned_dispatch_result_t *out) {
    if (out) out->rejected_unsigned_action = false;
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];
    if (sp->pubkey_set) {
        if (out) out->rejected_unsigned_action = true;
        return true;
    }
    if (len >= FRACTURE_CLAIM_SIZE) {
        uint32_t fracture_id = read_u32_le(&data[1]);
        uint32_t burst_nonce = read_u32_le(&data[5]);
        (void)submit_fracture_claim(w, player_idx, fracture_id,
                                    burst_nonce, data[9]);
    }
    return true;
}

bool server_dispatch_signed_action_payload(
    world_t *w,
    int player_idx,
    uint8_t action_type,
    const uint8_t *payload,
    uint16_t payload_len,
    server_receipt_chain_sink_fn receipt_sink,
    void *receipt_user,
    server_signed_action_dispatch_result_t *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
        out->station_identity_dirty = -1;
        out->pod_present_result =
            CARGO_POD_PRESENT_REJECT_BAD_ARGS;
    }
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];

    switch ((signed_action_type_t)action_type) {
    case SIGNED_ACTION_BUY_PRODUCT:
        if (payload_len >= 2) {
            uint8_t commodity = payload[0];
            uint8_t grade = payload[1];
            uint16_t action_id = server_signed_action_payload_id(
                payload, payload_len, 2);
            uint8_t action = (commodity < COMMODITY_COUNT)
                ? (uint8_t)(NET_ACTION_BUY_PRODUCT + commodity)
                : NET_ACTION_BUY_PRODUCT;
            server_begin_pending_action_result(w, sp, action_id, 0, action);
            if (commodity < COMMODITY_COUNT) {
                sp->input.buy_product = true;
                sp->input.buy_commodity = (commodity_t)commodity;
                sp->input.buy_grade = (grade <= MINING_GRADE_COUNT)
                    ? (mining_grade_t)grade
                    : MINING_GRADE_COUNT;
            }
        }
        return true;
    case SIGNED_ACTION_BUY_INGOT:
        if (payload_len >= 32) {
            uint16_t action_id = server_signed_action_payload_id(
                payload, payload_len, 32);
            server_begin_pending_action_result(
                w, sp, action_id, 0, NET_ACTION_BUY_INGOT);
            server_dispatch_buy_named_ingot(
                w, sp, player_idx, payload, receipt_sink, receipt_user);
        }
        return true;
    case SIGNED_ACTION_SELL_CARGO:
        if (payload_len >= 2) {
            uint8_t commodity = payload[0];
            uint8_t grade = payload[1];
            uint16_t action_id = server_signed_action_payload_id(
                payload, payload_len, 2);
            uint8_t action = (commodity < COMMODITY_COUNT)
                ? (uint8_t)(NET_ACTION_DELIVER_COMMODITY + commodity)
                : NET_ACTION_SELL_CARGO;
            server_begin_pending_action_result(w, sp, action_id, 0, action);
            sp->input.service_sell = true;
            sp->input.service_sell_only = (commodity < COMMODITY_COUNT)
                ? (commodity_t)commodity
                : COMMODITY_COUNT;
            if (grade < MINING_GRADE_COUNT) {
                sp->input.service_sell_grade = (mining_grade_t)grade;
                sp->input.service_sell_one = true;
            } else {
                sp->input.service_sell_grade = MINING_GRADE_COUNT;
                sp->input.service_sell_one = false;
            }
        }
        return true;
    case SIGNED_ACTION_DELIVER:
        if (payload_len >= 1) {
            uint16_t action_id = server_signed_action_payload_id(
                payload, payload_len, 1);
            server_begin_pending_action_result(
                w, sp, action_id, 0, NET_ACTION_SELL_CARGO);
            server_dispatch_deliver_named_ingot(
                w, sp, player_idx, payload[0], receipt_sink, receipt_user);
        }
        return true;
    case SIGNED_ACTION_PLACE_OUTPOST:
        if (payload_len >= 3) {
            uint16_t action_id = server_signed_action_payload_id(
                payload, payload_len, 3);
            server_begin_pending_action_result(
                w, sp, action_id, 0, NET_ACTION_PLACE_OUTPOST);
            sp->input.place_outpost = true;
            sp->input.place_target_station = (int8_t)payload[0];
            sp->input.place_target_ring = (int8_t)payload[1];
            sp->input.place_target_slot = (int8_t)payload[2];
        }
        return true;
    case SIGNED_ACTION_FRACTURE_CLAIM:
        if (payload_len >= 9) {
            uint32_t fracture_id = (uint32_t)payload[0]
                                 | ((uint32_t)payload[1] << 8)
                                 | ((uint32_t)payload[2] << 16)
                                 | ((uint32_t)payload[3] << 24);
            uint32_t burst_nonce = (uint32_t)payload[4]
                                 | ((uint32_t)payload[5] << 8)
                                 | ((uint32_t)payload[6] << 16)
                                 | ((uint32_t)payload[7] << 24);
            (void)submit_fracture_claim(w, player_idx, fracture_id,
                                        burst_nonce, payload[8]);
        }
        return true;
    case SIGNED_ACTION_INPUT_ACTION:
    {
        input_intent_t intent;
        uint16_t action_id = 0;
        uint8_t action = NET_ACTION_NONE;
        if (!server_parse_signed_input_action_payload(payload, payload_len,
                                                      &intent, &action_id,
                                                      &action)) {
            return true;
        }
        if (action_id != 0)
            server_begin_pending_action_result(w, sp, action_id, 0, action);
        server_merge_one_shot_input(&sp->input, &intent);
        if ((action >= NET_ACTION_BUY_SCAFFOLD_TYPED &&
             action < NET_ACTION_BUY_SCAFFOLD_TYPED + MODULE_COUNT) ||
            action == NET_ACTION_BUY_SCAFFOLD) {
            int s = sp->current_station;
            if (out && s >= 0 && s < MAX_STATIONS)
                out->station_identity_dirty = s;
        }
        return true;
    }
    case SIGNED_ACTION_PLAN:
        (void)server_apply_signed_plan_payload(sp, payload, payload_len);
        return true;
    case SIGNED_ACTION_PRESENT_POD:
    {
        cargo_pod_present_result_t result =
            CARGO_POD_PRESENT_REJECT_BAD_ARGS;
        uint16_t moved = 0;
        uint16_t action_id = 0;
        int events_before = w->events.count;
        bool present_event_valid = false;
        sim_event_t present_event = {0};
        if (payload &&
            (payload_len == 33 || payload_len == 35)) {
            action_id = server_signed_action_payload_id(
                payload, payload_len, 33);
            result = server_present_towed_pod(
                w, player_idx, payload[0], &payload[1],
                receipt_sink, receipt_user, &moved);
        } else {
            result = cargo_pod_present_reject(
                w, sp, CARGO_POD_PRESENT_REJECT_BAD_ARGS);
        }
        for (int i = events_before; i < w->events.count; i++) {
            const sim_event_t *ev = &w->events.events[i];
            if (ev->player_id != sp->id ||
                (ev->type != SIM_EVENT_ORDER_REJECTED &&
                 ev->type != SIM_EVENT_BUY)) {
                continue;
            }
            present_event_valid = true;
            present_event = *ev;
        }
        if (result != CARGO_POD_PRESENT_OK &&
            !present_event_valid) {
            present_event_valid = true;
            present_event = (sim_event_t){
                .type = SIM_EVENT_ORDER_REJECTED,
                .player_id = sp->id,
                .order_rejected = {
                    .reason =
                        cargo_pod_present_reject_reason(result),
                },
            };
        }
        /*
         * These ingress events are delivered immediately by the owning
         * transport together with their action-correlated result. They must
         * not remain in the per-tick buffer, even when a caller does not ask
         * for dispatch details, where world_sim_step() would erase or
         * misassociate them.
         */
        w->events.count = events_before;
        if (out) {
            out->pod_present_evaluated = true;
            out->pod_present_result = result;
            out->pod_present_moved = moved;
            out->pod_present_action_id = action_id;
            out->pod_present_event_valid = present_event_valid;
            if (present_event_valid)
                out->pod_present_event = present_event;
        }
        return true;
    }
    case SIGNED_ACTION_CLAIM_CONTRACT:
    case SIGNED_ACTION_CANCEL_CONTRACT:
    case SIGNED_ACTION_RECOVER_LEGACY_SAVE:
        /* Persistence owners intercept recovery after signature verification. */
        return true;
    case SIGNED_ACTION_COUNT:
    default:
        return false;
    }
}

bool server_dispatch_handoff_request(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_handoff_ticket_sink_fn ticket_sink,
    void *ticket_user) {
    if (!w || !data || len < NET_HANDOFF_REQUEST_SIZE ||
        player_idx < 0 || player_idx >= MAX_PLAYERS) {
        return false;
    }

    uint8_t source_wire = data[1];
    uint8_t dest_wire = data[2];
    int source_station = (source_wire == 0xFFu)
        ? w->players[player_idx].current_station
        : (int)source_wire;
    int dest_station = (int)dest_wire;
    uint32_t ttl_ticks = read_u32_le(&data[3]);
    handoff_ticket_t ticket;
    memset(&ticket, 0, sizeof(ticket));
    bool ok = handoff_issue_ticket_to_station(
        w, player_idx, source_station, dest_station, ttl_ticks, &ticket);

    if (ticket_sink) {
        ticket_sink(ticket_user,
                    ok ? NET_HANDOFF_STATUS_OK : NET_HANDOFF_STATUS_REJECTED,
                    (uint8_t)(source_station >= 0 && source_station < 256
                              ? source_station : 0xFF),
                    dest_wire,
                    ok ? &ticket : NULL);
    }
    return true;
}

bool server_dispatch_handoff_present(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_handoff_result_sink_fn result_sink,
    void *result_user) {
    if (!w || !data ||
        (size_t)len < 1u + HANDOFF_TICKET_SIZE + 4u ||
        player_idx < 0 || player_idx >= MAX_PLAYERS) {
        return false;
    }

    handoff_ticket_t ticket;
    uint8_t ticket_hash[32];
    ship_t presented;
    size_t consumed = 0;
    int dest_station = -1;
    handoff_flow_result_t hr = HANDOFF_FLOW_REJECT_BAD_ARGS;
    uint32_t snapshot_len = read_u32_le(&data[1 + HANDOFF_TICKET_SIZE]);
    size_t snapshot_off = 1u + HANDOFF_TICKET_SIZE + 4u;
    memset(&ticket, 0, sizeof(ticket));
    memset(ticket_hash, 0, sizeof(ticket_hash));
    memset(&presented, 0, sizeof(presented));

    if (handoff_ticket_unpack(&data[1], &ticket))
        handoff_ticket_hash(&ticket, ticket_hash);

    if (snapshot_len <= HANDOFF_SHIP_SNAPSHOT_MAX_SIZE &&
        (size_t)len >= snapshot_off + (size_t)snapshot_len &&
        handoff_ship_snapshot_unpack(&data[snapshot_off],
                                     (size_t)snapshot_len,
                                     &presented, &consumed) &&
        consumed == (size_t)snapshot_len) {
        hr = handoff_accept_presented_ship(w, player_idx, &ticket,
                                           &presented, &dest_station);
    }

    if (result_sink) {
        result_sink(result_user,
                    hr == HANDOFF_FLOW_OK ? NET_HANDOFF_STATUS_OK
                                          : NET_HANDOFF_STATUS_REJECTED,
                    (uint8_t)hr,
                    (uint8_t)(dest_station >= 0 && dest_station < 256
                              ? dest_station : 0xFF),
                    ticket_hash);
    }
    ship_cleanup(&presented);
    return true;
}

static void server_player_apply_queued_movement(server_player_t *sp,
                                                uint32_t tick) {
    if (!sp) return;
    uint8_t consumed = 0;
    bool tractor_changed = false;
    uint8_t count = sp->movement_queue_count;
    while (consumed < count) {
        const movement_input_cmd_t *cmd = &sp->movement_queue[consumed];
        if (sim_tick_after(cmd->apply_tick, tick)) break;
        if (cmd->input_seq == 0 || sp->last_input_seq == 0 ||
            input_seq_after(cmd->input_seq, sp->last_input_seq)) {
            /* Late press and release can share a tick. Simulate each edge
             * once before acknowledging the next one. */
            if (sp->input.tractor_hold != cmd->intent.tractor_hold) {
                if (tractor_changed) break;
                tractor_changed = true;
            }
            apply_movement_intent(sp, &cmd->intent);
            sp->last_input_seq = cmd->input_seq;
            sp->last_input_tick = tick;
            sp->last_input_client_sent_ms = cmd->client_sent_ms;
            sp->last_input_server_recv_ms = cmd->server_recv_ms;
        }
        consumed++;
    }
    if (consumed == 0) return;
    sp->movement_queue_count = (uint8_t)(count - consumed);
    if (sp->movement_queue_count > 0) {
        memmove(&sp->movement_queue[0], &sp->movement_queue[consumed],
                sp->movement_queue_count * sizeof(sp->movement_queue[0]));
    }
}

enum {
    SIGNAL_FIELD_DECAY_STEP_TICKS = 120u,
    SIGNAL_FIELD_DECAY_HALF_LIFE_TICKS = 120u * 60u,
};

static void step_signal_field_decay(world_t *w) {
    if (!w) return;
    /* Lay down this tick's physical traces before decaying the field, so a
     * live source always wins against its own decay. */
    scent_step(w);
    if (w->signal_field_decay_tick == 0u) {
        w->signal_field_decay_tick = w->tick;
        return;
    }
    if (w->tick - w->signal_field_decay_tick < SIGNAL_FIELD_DECAY_STEP_TICKS)
        return;
    signal_field_decay(&w->signal_field, w->tick,
                       SIGNAL_FIELD_DECAY_HALF_LIFE_TICKS);
    w->signal_field_decay_tick = w->tick;
}

#ifdef SIM_PROFILE
typedef enum {
    SIM_PROF_BOOKKEEPING,
    SIM_PROF_STATIONS,
    SIM_PROF_ASTEROIDS,
    SIM_PROF_CARGO,
    SIM_PROF_GRAVITY,
    SIM_PROF_PRODUCTION,
    SIM_PROF_MANIFEST,
    SIM_PROF_WORLD_OBJECTS,
    SIM_PROF_NPCS,
    SIM_PROF_PLAYERS,
    SIM_PROF_COLLISIONS,
    SIM_PROF_SYNC,
    SIM_PROF_COUNT,
} sim_profile_phase_t;

typedef struct {
    double total_sec;
    double max_sec;
    uint64_t samples;
} sim_profile_accum_t;

#ifndef SIM_PROFILE_DEFAULT_WINDOW_SEC
#define SIM_PROFILE_DEFAULT_WINDOW_SEC 10.0
#endif

static sim_profile_accum_t sim_profile_accum[SIM_PROF_COUNT];
static uint32_t sim_profile_window_start_tick;
static double sim_profile_window_start_sim_sec;
static double sim_profile_window_sec = SIM_PROFILE_DEFAULT_WINDOW_SEC;
static bool sim_profile_window_started;
static bool sim_profile_configured;
static bool sim_profile_enabled = true;

static const char *sim_profile_phase_name(sim_profile_phase_t phase) {
    static const char *names[SIM_PROF_COUNT] = {
        "book",
        "stations",
        "asteroids",
        "cargo",
        "gravity",
        "production",
        "manifest",
        "objects",
        "npcs",
        "players",
        "collisions",
        "sync",
    };
    return names[phase];
}

static bool sim_profile_env_truthy(const char *value) {
    if (!value || value[0] == '\0') return false;
    if (strcmp(value, "0") == 0) return false;
    if (strcmp(value, "false") == 0) return false;
    if (strcmp(value, "FALSE") == 0) return false;
    if (strcmp(value, "off") == 0) return false;
    if (strcmp(value, "OFF") == 0) return false;
    if (strcmp(value, "no") == 0) return false;
    if (strcmp(value, "NO") == 0) return false;
    return true;
}

static void sim_profile_configure_once(void) {
    if (sim_profile_configured) return;
    sim_profile_configured = true;

    const char *enabled = getenv("SIM_PROFILE");
    if (enabled)
        sim_profile_enabled = sim_profile_env_truthy(enabled);

    const char *window = getenv("SIM_PROFILE_WINDOW_SEC");
    if (window && window[0] != '\0') {
        char *end = NULL;
        double seconds = strtod(window, &end);
        if (end != window && isfinite(seconds) && seconds > 0.0)
            sim_profile_window_sec = seconds;
    }
}

static double sim_profile_clock_now(void) {
#ifdef __EMSCRIPTEN__
    double ms = emscripten_get_now();
    return ms > 0.0 ? ms * 0.001 : 0.0;
#elif defined(_WIN32)
    static LARGE_INTEGER freq;
    static bool have_freq;
    LARGE_INTEGER now;
    if (!have_freq) {
        QueryPerformanceFrequency(&freq);
        have_freq = true;
    }
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
    return (double)time(NULL);
#else
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC)
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
    return (double)time(NULL);
#endif
}

static double sim_profile_begin_phase(void) {
    if (!sim_profile_enabled) return 0.0;
    return sim_profile_clock_now();
}

static void sim_profile_record(sim_profile_phase_t phase, double start) {
    if (!sim_profile_enabled) return;
    double end = sim_profile_clock_now();
    if (end < start) return;
    double sec = end - start;
    sim_profile_accum_t *acc = &sim_profile_accum[phase];
    acc->total_sec += sec;
    if (sec > acc->max_sec) acc->max_sec = sec;
    acc->samples++;
}

static void sim_profile_begin_step(void) {
    sim_profile_configure_once();
}

static void sim_profile_maybe_dump(const world_t *w) {
    if (!sim_profile_enabled) return;
    if (!w) return;
    if (!sim_profile_window_started) {
        sim_profile_window_started = true;
        sim_profile_window_start_tick = w->tick;
        sim_profile_window_start_sim_sec = (double)w->time;
        return;
    }
    uint32_t elapsed_ticks = w->tick - sim_profile_window_start_tick;
    double elapsed_sim_sec = (double)w->time - sim_profile_window_start_sim_sec;
    if (elapsed_sim_sec < sim_profile_window_sec) return;

    double total_sec = 0.0;
    for (int i = 0; i < SIM_PROF_COUNT; i++)
        total_sec += sim_profile_accum[i].total_sec;

    printf("[sim-profile] ticks=%u sim_sec=%.3f measured_ms=%.3f\n",
           (unsigned)elapsed_ticks, elapsed_sim_sec, total_sec * 1000.0);
    for (int i = 0; i < SIM_PROF_COUNT; i++) {
        const sim_profile_accum_t *acc = &sim_profile_accum[i];
        double avg_ms = acc->samples > 0
            ? (acc->total_sec * 1000.0) / (double)acc->samples
            : 0.0;
        double share = total_sec > 0.0 ? (acc->total_sec / total_sec) * 100.0 : 0.0;
        printf("[sim-profile] phase=%-11s share=%6.2f total=%.3fms avg=%.3fms max=%.3fms samples=%llu\n",
               sim_profile_phase_name((sim_profile_phase_t)i), share,
               acc->total_sec * 1000.0, avg_ms,
               acc->max_sec * 1000.0, (unsigned long long)acc->samples);
    }
    memset(sim_profile_accum, 0, sizeof(sim_profile_accum));
    sim_profile_window_start_tick = w->tick;
    sim_profile_window_start_sim_sec = (double)w->time;
}

#define SIM_PROFILE_BEGIN(var) double var = sim_profile_begin_phase()
#define SIM_PROFILE_END(phase, var) sim_profile_record((phase), (var))
#else
#define sim_profile_begin_step() ((void)0)
#define SIM_PROFILE_BEGIN(var) ((void)0)
#define SIM_PROFILE_END(phase, var) ((void)0)
#define sim_profile_maybe_dump(w) ((void)0)
#endif

typedef enum {
    SHIP_ACTOR_PLAYER = 0,
    SHIP_ACTOR_NPC = 1,
} ship_actor_kind_t;

typedef struct {
    ship_t *ship;
    const uint8_t *session_token;
    int actor_slot;
    ship_actor_kind_t kind;
} ship_collision_actor_t;

/* Project a live controller from the authoritative ship component slot.
 * Controller state only decides liveness/docking and damage attribution;
 * position, velocity, hull class, and collision response stay in ships[]. */
static bool world_ship_collision_actor(world_t *w, int ship_slot,
                                       ship_collision_actor_t *out) {
    if (!w || !out || ship_slot < 0 || ship_slot >= WORLD_SHIP_CAP ||
        !w->ships[ship_slot].active) {
        return false;
    }
    if (ship_slot < MAX_PLAYERS) {
        int player_slot = ship_slot - WORLD_PLAYER_SHIP_BASE;
        server_player_t *sp = &w->players[player_slot];
        if (!server_player_is_gameplay_ready(sp) || sp->docked ||
            (sp->connection && sp->connection->resume_deadline_ms) ||
            world_ship_resolve(w, sp->ship_ref) !=
                &w->ships[ship_slot].component) {
            return false;
        }
        *out = (ship_collision_actor_t){
            .ship = &w->ships[ship_slot].component,
            .session_token = sp->session_token,
            .actor_slot = player_slot,
            .kind = SHIP_ACTOR_PLAYER,
        };
        return true;
    }

    int npc_slot = ship_slot - WORLD_NPC_SHIP_BASE;
    npc_ship_t *npc = &w->npc_ships[npc_slot];
    if (!npc->active || npc->state == NPC_STATE_DOCKED ||
        world_ship_resolve(w, npc->ship_ref) !=
            &w->ships[ship_slot].component) {
        return false;
    }
    *out = (ship_collision_actor_t){
        .ship = &w->ships[ship_slot].component,
        .session_token = npc->session_token,
        .actor_slot = npc_slot,
        .kind = SHIP_ACTOR_NPC,
    };
    return true;
}

static void apply_ship_actor_ram_damage(world_t *w,
                                        const ship_collision_actor_t *target,
                                        float damage,
                                        const uint8_t source_token[8],
                                        vec2 source_pos) {
    if (!w || !target || damage <= 0.0f) return;
    if (target->kind == SHIP_ACTOR_PLAYER) {
        apply_ship_damage_attributed(
            w, &w->players[target->actor_slot], damage, source_token,
            DEATH_CAUSE_RAM, source_pos);
    } else {
        apply_npc_ship_damage_attributed(
            w, target->actor_slot, damage, source_token, DEATH_CAUSE_RAM);
    }
}

static void resolve_world_ship_collisions(world_t *w) {
    if (!w) return;
    for (int i = 0; i < WORLD_SHIP_CAP; i++) {
        ship_collision_actor_t a;
        if (!world_ship_collision_actor(w, i, &a)) continue;
        for (int j = i + 1; j < WORLD_SHIP_CAP; j++) {
            ship_collision_actor_t b;
            if (!world_ship_collision_actor(w, j, &b)) continue;

            float minimum = ship_hull_def(a.ship)->ship_radius +
                            ship_hull_def(b.ship)->ship_radius;
            vec2 delta = v2_sub(a.ship->pos, b.ship->pos);
            float d_sq = v2_len_sq(delta);
            if (d_sq >= minimum * minimum) continue;
            float d = fixp_sqrtf(d_sq);
            vec2 normal = d > 0.00001f
                ? v2_scale(delta, 1.0f / d)
                : actor_stack_normal(i, j);
            float overlap = minimum - d;
            a.ship->pos = v2_add(
                a.ship->pos, v2_scale(normal, overlap * 0.5f));
            b.ship->pos = v2_sub(
                b.ship->pos, v2_scale(normal, overlap * 0.5f));

            float rel_vel = v2_dot(v2_sub(a.ship->vel, b.ship->vel), normal);
            if (rel_vel >= 0.0f) continue;
            float impact = -rel_vel;
            vec2 impulse = v2_scale(normal, rel_vel * 0.6f);
            a.ship->vel = v2_sub(a.ship->vel, impulse);
            b.ship->vel = v2_add(b.ship->vel, impulse);

            float damage = collision_damage_for(impact, 0.7f);
            if (damage <= 0.0f) {
                if (a.kind == SHIP_ACTOR_PLAYER)
                    note_ship_bump(w, &w->players[a.actor_slot], b.ship->pos, impact, DEATH_CAUSE_RAM);
                if (b.kind == SHIP_ACTOR_PLAYER)
                    note_ship_bump(w, &w->players[b.actor_slot], a.ship->pos, impact, DEATH_CAUSE_RAM);
                continue;
            }
            vec2 a_pos = a.ship->pos;
            vec2 b_pos = b.ship->pos;
            apply_ship_actor_ram_damage(
                w, &a, damage, b.session_token, b_pos);
            apply_ship_actor_ram_damage(
                w, &b, damage, a.session_token, a_pos);
        }
    }
}

void world_sim_step(world_t *w, float dt) {
    sim_profile_begin_step();

    /* Raw ship pointers are derived caches only. World copies, reconnect
     * transfers, and save staging may move controller records between ticks;
     * resolve every cache from its generation-checked handle before systems
     * are allowed to observe it. */
    world_rebind_ship_controllers(w);

    SIM_PROFILE_BEGIN(prof_bookkeeping);
    w->events.count = 0;
    memset(w->bumps, 0, sizeof(w->bumps));
    sim_interactions_clear(w);
    w->tick++;
    w->time = world_time_from_tick(w->tick);
    step_signal_field_decay(w);
    SIM_PROFILE_END(SIM_PROF_BOOKKEEPING, prof_bookkeeping);

    SIM_PROFILE_BEGIN(prof_stations);
    step_station_ring_dynamics(w, dt);
    step_station_jostle(w, dt);
    SIM_PROFILE_END(SIM_PROF_STATIONS, prof_stations);

    SIM_PROFILE_BEGIN(prof_asteroids);
    sim_step_asteroid_dynamics(w, dt);
    maintain_asteroid_field(w, dt);
    spatial_grid_build(w);
    SIM_PROFILE_END(SIM_PROF_ASTEROIDS, prof_asteroids);

    SIM_PROFILE_BEGIN(prof_cargo);
    step_station_cargo_pod_tractors(w, dt);
    step_cargo_pods(w, dt);
    SIM_PROFILE_END(SIM_PROF_CARGO, prof_cargo);

    SIM_PROFILE_BEGIN(prof_gravity);
    /* Gravity + asteroid-pair collisions stay at 30 Hz. Player-visible
     * station contact for large and explicitly towed rocks runs every
     * physics tick below; coupling it to this block caused visible 30 Hz
     * position jumps near station walls. */
    w->gravity_accumulator += dt;
    if (w->gravity_accumulator >= 1.0f / 30.0f) {
        float gdt = w->gravity_accumulator;
        w->gravity_accumulator = 0.0f;
        asteroid_pair_plan_t pair_plan;
        bool pair_plan_ok = asteroid_pair_plan_build(w, &pair_plan);
        if (pair_plan_ok) {
            step_asteroid_gravity(w, gdt, &pair_plan);
            resolve_asteroid_collisions(w, &pair_plan);
        }
        /* Loose S fragments are station production inputs. Keep their
         * established 30 Hz contact cadence so furnace/birth capture paths
         * can cross the visible shell without fighting a hard projection on
         * every substep. */
        resolve_asteroid_station_collisions(w);
    }
    /* Large rocks and explicitly towed fragments need immediate contact.
     * These are the bodies whose 30 Hz push-outs were visible to players. */
    resolve_asteroid_station_collisions_frequent(w);
    SIM_PROFILE_END(SIM_PROF_GRAVITY, prof_gravity);

    SIM_PROFILE_BEGIN(prof_production);
    step_fracture_claims(w);
    step_furnace_smelting(w, dt);
    sim_step_refinery_production(w, dt);
    sim_step_station_production(w, dt);
    step_dock_repair_kit_fab(w, dt);
    step_shipyard_shipbuilding(w, dt);
    step_module_flow(w, dt);
    world_refresh_station_physical_inventories(w);
    SIM_PROFILE_END(SIM_PROF_PRODUCTION, prof_production);

    SIM_PROFILE_BEGIN(prof_manifest);
    SIM_PROFILE_END(SIM_PROF_MANIFEST, prof_manifest);

    SIM_PROFILE_BEGIN(prof_world_objects);
    step_module_activation(w, dt);
    signal_intelligence_step_frontier_director(w, dt);
    step_scaffolds(w, dt);
    step_contracts(w, dt);
    step_delivery_shipments(w);
    SIM_PROFILE_END(SIM_PROF_WORLD_OBJECTS, prof_world_objects);

    SIM_PROFILE_BEGIN(prof_npcs);
    step_npc_ships(w, dt);
    generate_npc_distress_contracts(w, dt);
    delivery_maybe_post_credit_contracts(w);
    SIM_PROFILE_END(SIM_PROF_NPCS, prof_npcs);

    SIM_PROFILE_BEGIN(prof_players);
    for (int p = 0; p < MAX_PLAYERS; p++) {
        if (!server_player_is_gameplay_ready(&w->players[p])) continue;
        if (w->players[p].connection &&
            w->players[p].connection->resume_deadline_ms) continue;
        server_player_apply_queued_movement(&w->players[p], w->tick);
        step_player(w, &w->players[p], dt);
        corridor_report(w, p);
    }
    SIM_PROFILE_END(SIM_PROF_PLAYERS, prof_players);

    SIM_PROFILE_BEGIN(prof_collisions);
    resolve_world_ship_collisions(w);
    sim_limit_asteroid_speeds(w);
    SIM_PROFILE_END(SIM_PROF_COLLISIONS, prof_collisions);

    SIM_PROFILE_BEGIN(prof_sync);
    reconcile_tractor_relationships(w);
    publish_cargo_pod_module_tractor_interactions(w);
    world_refresh_station_hull_inventories(w);
    world_refresh_station_physical_inventories(w);
    SIM_PROFILE_END(SIM_PROF_SYNC, prof_sync);
    sim_profile_maybe_dump(w);
}

/* ================================================================== */
/* Public: world_sim_step_player_only                                 */
/* ================================================================== */

static input_intent_t player_only_movement_intent(input_intent_t in) {
    in.dock = false;
    in.launch = false;
    in.interact = false;
    in.service_sell = false;
    in.service_sell_one = false;
    in.service_repair = false;
    in.upgrade_mining = false;
    in.upgrade_hold = false;
    in.upgrade_tractor = false;
    in.place_outpost = false;
    in.add_plan = false;
    in.create_planned_outpost = false;
    in.cancel_planned_outpost = false;
    in.cancel_plan_slot = false;
    in.buy_scaffold_kit = false;
    in.commission_ship = false;
    in.buy_product = false;
    in.buy_station_pod = false;
    in.hail = false;
    in.release_tow = false;
    in.reset = false;
    in.toggle_autopilot = false;
    return in;
}

static void step_player_only_towed_body_drift(world_t *w,
                                              const server_player_t *sp,
                                              float dt) {
    if (!w || !sp) return;

    int frag_cap = (int)(sizeof(sp->ship->towed_fragments) /
                         sizeof(sp->ship->towed_fragments[0]));
    int frag_count = sp->ship->towed_count;
    if (frag_count > frag_cap) frag_count = frag_cap;
    for (int t = 0; t < frag_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx < 0 || idx >= MAX_ASTEROIDS) continue;
        asteroid_t *a = &w->asteroids[idx];
        if (!a->active) continue;
        sim_body_t body = sim_body_from_asteroid(a);
        body.flags |= SIM_BODY_FLAG_TOWED;
        sim_body_advance(body, dt);
    }

    int pod_cap = (int)(sizeof(sp->ship->towed_pods) /
                        sizeof(sp->ship->towed_pods[0]));
    int pod_count = sp->ship->towed_pod_count;
    if (pod_count > pod_cap) pod_count = pod_cap;
    for (int t = 0; t < pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx < 0 || idx >= MAX_CARGO_PODS) continue;
        cargo_pod_t *pod = &w->cargo_pods[idx];
        if (!pod->active) continue;
        sim_body_t body = sim_body_from_cargo_pod(pod);
        body.flags |= SIM_BODY_FLAG_TOWED | SIM_BODY_FLAG_DRAG;
        body.velocity_multiplier = 1.0f / (1.0f + 0.35f * dt);
        sim_body_advance(body, dt);
    }
}

void world_sim_step_player_only(world_t *w, int player_idx, float dt) {
    w->events.count = 0;
    if ((unsigned)player_idx < MAX_PLAYERS) w->bumps[player_idx].speed = 0.0f;
    /* `w->interactions` is an authoritative presentation stream. Local
     * player prediction never emits interactions, so clearing it here
     * erased station tractor beams immediately after their packet arrived.
     * The next semantic heartbeat can be many seconds away; preserve the
     * stream until the network replaces it. */
    /* Do NOT advance w->time or w->tick — both are server-authoritative. */
    if (player_idx < 0 || player_idx >= MAX_PLAYERS) return;
    server_player_t *sp = &w->players[player_idx];
    if (!server_player_is_gameplay_ready(sp)) return;
    input_intent_t saved_input = sp->input;
    w->player_only_mode = true;  /* suppress damage and world mutation */
    step_player_only_towed_body_drift(w, sp, dt);
    /* Predict the same station contacts as authority before applying tow
     * forces. Without this, locally predicted cargo passes through a wall,
     * then jumps back to each authoritative contact pose. */
    for (int t = 0; t < sp->ship->towed_count; t++) {
        int idx = sp->ship->towed_fragments[t];
        if (idx >= 0 && idx < MAX_ASTEROIDS)
            resolve_asteroid_station_collision(w, idx);
    }
    for (int t = 0; t < sp->ship->towed_pod_count; t++) {
        int idx = sp->ship->towed_pods[t];
        if (idx >= 0 && idx < MAX_CARGO_PODS)
            (void)resolve_cargo_pod_station_collisions(w, idx);
    }
    sp->input = player_only_movement_intent(saved_input);
    step_player(w, sp, dt);
    for (int t = 0; t < sp->ship->towed_count; ++t) {
        int idx = sp->ship->towed_fragments[t];
        if (idx >= 0 && idx < MAX_ASTEROIDS && w->asteroids[idx].active)
            sim_limit_tow_velocity(&w->asteroids[idx].vel);
    }
    w->player_only_mode = false;
    sp->input = saved_input;
}

/* ================================================================== */
/* Public: world_reset                                                */
/* ================================================================== */

void world_cleanup(world_t *w) {
    if (!w) return;
    for (int i = 0; i < WORLD_SHIP_CAP; i++)
        ship_cleanup(&w->ships[i].component);
    for (int i = 0; i < MAX_SHIP_ASSETS; i++)
        ship_cleanup(&w->ship_assets[i].stored_ship);
    for (int i = 0; i < MAX_STATIONS; i++)
        station_cleanup(&w->stations[i]);
    free(w->payout_journal.entries);
    w->payout_journal.entries = NULL;
    w->payout_journal.count = 0;
    w->payout_journal.capacity = 0;
    free(w->signal_cache.strength);
    w->signal_cache.strength = NULL;
    w->signal_cache.beacon_count = 0;
    w->signal_cache.beacon_valid = false;
    w->signal_cache.valid = false;
    spatial_grid_destroy(&w->asteroid_grid);
}

void world_seed_station_manifests(world_t *w) {
    if (!w) return;
    for (int i = 0; i < MAX_STATIONS; i++) {
        if (!station_exists(&w->stations[i])) continue;
        uint8_t origin[8] = { 'S','E','E','D','0','0','0','0' };
        origin[7] = (uint8_t)('0' + (i % 10));
        for (int c = COMMODITY_RAW_ORE_COUNT; c < COMMODITY_COUNT; c++) {
            float legacy = w->stations[i]._inventory_cache[c];
            int inventory_units = (int)floorf(legacy + 0.0001f);
            float residue = legacy - (float)inventory_units;
            if (residue < 0.0f || residue >= 1.0f) residue = 0.0f;
            w->stations[i]._inventory_cache[c] = 0.0f;
            w->stations[i]._finished_residue[c] = residue;
            int manifest_units =
                manifest_count_by_commodity(&w->stations[i].manifest,
                                            (commodity_t)c);
            if (inventory_units > manifest_units) {
                (void)station_finished_mint(&w->stations[i], (commodity_t)c,
                                            inventory_units - manifest_units,
                                            origin);
            }
        }
    }
}

void world_ensure_seeded_freeport(world_t *w) {
    if (!w) return;
    station_t *st = &w->stations[SIGNAL_FREEPORT_STATION_INDEX];
    if (station_exists(st)) return;

    station_reset(st);
    (void)station_manifest_bootstrap(st);
    station_authority_init_seeded(st, w->belt_seed,
                                  (uint32_t)SIGNAL_FREEPORT_STATION_INDEX);
    chain_log_health_set(st, CHAIN_HEALTH_FRESH, false,
                         0, NULL, "fresh chain; not verified yet");

    snprintf(st->name, sizeof(st->name), "%s", "Blackglass Freeport");
    st->pos = v2(1200.0f, 11000.0f);
    st->radius = 34.0f;
    st->dock_radius = 220.0f;
    st->signal_range = 0.0f;
    st->base_price[COMMODITY_FERRITE_INGOT] = 18.0f;
    st->base_price[COMMODITY_CUPRITE_INGOT] = 20.0f;
    st->base_price[COMMODITY_CRYSTAL_INGOT] = 24.0f;
    st->base_price[COMMODITY_FRAME] = 8.0f;
    st->base_price[COMMODITY_LASER_MODULE] = 32.0f;
    st->base_price[COMMODITY_TRACTOR_MODULE] = 34.0f;
    st->base_price[COMMODITY_REPAIR_KIT] = 1.0f;
    st->base_price[COMMODITY_ENGINE_MODULE] = 30.0f;
    add_module_at(st, MODULE_DOCK, 1, 0);
    st->arm_count = 1;
    rebuild_station_services(st);
    snprintf(st->station_slug, sizeof(st->station_slug), "blackglass");
    snprintf(st->currency_name, sizeof(st->currency_name), "blackglass chits");
    station_faction_seed_station(st, SIGNAL_FREEPORT_STATION_INDEX);
    snprintf(st->hail_message, sizeof(st->hail_message),
             "Blackglass Freeport. No relay, no questions. Cargo bought as-is.");
    snprintf(st->rati_hail_message, sizeof(st->rati_hail_message),
             "Blackglass recognizes the mark. Keep it off the open relay.");
    if (w->station_count <= SIGNAL_FREEPORT_STATION_INDEX)
        w->station_count = SIGNAL_FREEPORT_STATION_INDEX + 1;
    if (!world_ensure_station_actor_ids(w)) {
        station_cleanup(st);
        memset(st, 0, sizeof(*st));
        (void)station_manifest_bootstrap(st);
        if (w->station_count ==
            SIGNAL_FREEPORT_STATION_INDEX + 1) {
            w->station_count =
                SIGNAL_FREEPORT_STATION_INDEX;
        }
    }
}

/* Build and emit one CHAIN_EVT_OPERATOR_POST event of the given kind +
 * tier, with `text` as the payload body. The chain payload is a
 * fixed-prefix 38-byte header followed by the UTF-8 text bytes (no
 * NUL terminator). Caller passes `text_len` separately so empty texts
 * (or text already bounded) work. */
static void emit_operator_post(world_t *w, station_t *st,
                               uint8_t kind, uint8_t tier,
                               const char *text, int text_len) {
    if (text_len < 0) text_len = 0;
    if (text_len > 256) text_len = 256;
    chain_payload_operator_post_t hdr = {
        .kind = kind,
        .tier = tier,
        .ref_id = 0,
        .text_len = (uint16_t)text_len,
    };
    sha256_bytes((const uint8_t *)text, (size_t)text_len, hdr.text_sha256);
    uint8_t payload[38 + 256];
    memcpy(payload, &hdr, 38);
    /* memcpy(NULL, ..., 0) is UB per the C standard even with size 0.
     * The chain_log_emit doesn't read the body bytes when text_len == 0,
     * but we still memcpy for a populated payload prefix. Guard so a
     * paranoid caller passing NULL+0 doesn't trip pedantic sanitizers. */
    if (text_len > 0 && text != NULL) {
        memcpy(payload + 38, text, (size_t)text_len);
    }
    (void)chain_log_emit(w, st, CHAIN_EVT_OPERATOR_POST,
                         payload, (uint16_t)(38 + text_len));
}

/* Default per-station rarity-tier flavor text. Indexed by [station_idx][tier].
 * These are the *seed* values written into the chain log on world_reset; an
 * operator-push flow can later append `EVT_OPERATOR_POST(kind=RARITY_TIER, tier=N)`
 * events whose text supersedes these. Clients walking the chain log use the
 * latest event per (kind, tier) tuple as the canonical content.
 *
 * Tier 0 (common, 80–100% signal): generic hospitality.
 * Tier 1 (uncommon, 50–80%): mild personality / station chatter.
 * Tier 2 (rare, 20–50%): real station lore.
 * Tier 3 (ultra_rare, 0–20%): cryptic, in genre. Far from signal.
 *
 * Voice direction lives in client/station_voice.h; tone here matches the
 * three starter stations' established personalities. */
static const char *const DEFAULT_STATION_TIER_TEXT[3][4] = {
    /* Prospect Refinery (0) — pragmatic, tired, notices everything. */
    {
        "Prospect Refinery, foreman speaking. Furnaces hot, ore moving. Standard rates today.",
        "Night shift's been running 18% over throughput. Won't say why. We're not asking.",
        "Prospect was the first furnace in this arc. The original ferrite is still load-bearing.",
        "There's a hopper in the back we never open. The tag predates the station charter.",
    },
    /* Kepler Yard (1) — engineer, talks to machines, perks up for construction. */
    {
        "Kepler Yard, machinist on duty. Frames pressing on schedule. Corridor work takes priority.",
        "Foreman Kepler used to tell apprentices: a relay is just a promise with mass.",
        "The Helios corridor failed in sections. The logs say damaged. The crews said deliberate.",
        "You shouldn't be hearing this. Yard signal is bleeding into the old booster line.",
    },
    /* Helios Works (2) — ambitious, enthusiastic, "we" meaning "I". */
    {
        "Helios Works. Prestige fabrication. Corridor degraded; docking lane remains live.",
        "The Director walked the smelting floor at dawn. She left a coin on the cold furnace.",
        "The corridor was safe when the boosters stacked. Now Blackglass hears the gaps first.",
        "We received a transmission from the broken relay. The signature was authentic. The author is dead.",
    },
};

/* Seed a station's chain log with the initial hail-message OPERATOR_POST
 * plus four rarity-tier events. Each tier event carries real flavor text
 * from DEFAULT_STATION_TIER_TEXT — the SHA-256 in the chain header binds
 * to actual content, so a verifier walking the log can prove a station
 * authored a specific tier message at a specific tick.
 *
 * Non-root stations emit the hail message but skip the tier events:
 * there's no authored content for off-relay ports or outposts yet. */
static void seed_station_motd_chain_events(world_t *w, station_t *st,
                                           int station_idx) {
    emit_operator_post(w, st, 0 /* HAIL_MOTD */, 0,
                       st->hail_message, (int)strlen(st->hail_message));
    if (station_idx < 0 || station_idx >= SIGNAL_ROOT_STATION_COUNT) return;
    for (int tier_idx = 0; tier_idx < 4; tier_idx++) {
        const char *text = DEFAULT_STATION_TIER_TEXT[station_idx][tier_idx];
        emit_operator_post(w, st, 2 /* RARITY_TIER */,
                           (uint8_t)tier_idx,
                           text,
                           (int)strlen(text));
    }
}

typedef struct {
    cargo_unit_t *unit;
    bool needs_append;
} legacy_cargo_anchor_candidate_t;

static bool legacy_cargo_anchor_bytes_zero(const uint8_t *bytes, size_t len) {
    if (!bytes) return false;
    uint8_t any = 0;
    for (size_t i = 0; i < len; i++) any |= bytes[i];
    return any == 0;
}

static bool legacy_cargo_anchor_unit_valid(const cargo_unit_t *unit) {
    cargo_kind_t expected_kind;
    return unit != NULL &&
           unit->recipe_id == (uint16_t)RECIPE_LEGACY_MIGRATE &&
           unit->commodity >= (uint8_t)COMMODITY_RAW_ORE_COUNT &&
           unit->commodity < (uint8_t)COMMODITY_COUNT &&
           cargo_kind_for_commodity(
               (commodity_t)unit->commodity, &expected_kind) &&
           unit->kind == (uint8_t)expected_kind &&
           unit->grade < (uint8_t)MINING_GRADE_COUNT &&
           unit->quantity == 1 &&
           !legacy_cargo_anchor_bytes_zero(unit->pub, sizeof(unit->pub)) &&
           legacy_cargo_anchor_bytes_zero(
               unit->parent_merkle, sizeof(unit->parent_merkle));
}

static int legacy_cargo_anchor_candidate_compare(
    const void *lhs, const void *rhs) {
    const legacy_cargo_anchor_candidate_t *a =
        (const legacy_cargo_anchor_candidate_t *)lhs;
    const legacy_cargo_anchor_candidate_t *b =
        (const legacy_cargo_anchor_candidate_t *)rhs;
    return memcmp(a->unit->pub, b->unit->pub, sizeof(a->unit->pub));
}

static bool legacy_cargo_anchor_station_can_initialize_history(
    const station_t *station) {
    static const uint8_t zero_hash[32] = {0};
    if (!station || station->chain_append_blocked ||
        station->chain_event_count != 0 ||
        memcmp(station->chain_last_hash, zero_hash,
               sizeof(zero_hash)) != 0 ||
        station->authority_registry_count != 1 ||
        !station_authority_registry_validate(station)) {
        return false;
    }
    const station_authority_record_t *record =
        &station->authority_registry[0];
    return record->lifecycle == STATION_AUTHORITY_LIFECYCLE_CURRENT &&
           memcmp(record->pubkey, station->station_pubkey,
                  sizeof(record->pubkey)) == 0;
}

bool world_anchor_legacy_cargo_origins(
    world_t *w, int station_idx,
    cargo_unit_t *const *units, size_t unit_count) {
    if (!w || station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx]) ||
        (unit_count > 0 && !units) ||
        unit_count > UINT16_MAX ||
        !chain_log_disk_enabled()) {
        return false;
    }
    if (unit_count == 0) return true;

    station_t *station = &w->stations[station_idx];
    if (!station_authority_registry_validate(station) ||
        station->chain_append_blocked) {
        return false;
    }

    legacy_cargo_anchor_candidate_t *candidates =
        calloc(unit_count, sizeof(*candidates));
    if (!candidates) return false;
    bool ok = false;

    for (size_t i = 0; i < unit_count; i++) {
        if (!legacy_cargo_anchor_unit_valid(units[i])) goto cleanup;
        candidates[i].unit = units[i];
    }
    qsort(candidates, unit_count, sizeof(*candidates),
          legacy_cargo_anchor_candidate_compare);
    for (size_t i = 1; i < unit_count; i++) {
        if (memcmp(candidates[i - 1].unit->pub,
                   candidates[i].unit->pub,
                   sizeof(candidates[i].unit->pub)) == 0) {
            goto cleanup;
        }
    }

    bool may_initialize =
        legacy_cargo_anchor_station_can_initialize_history(station);
    for (size_t i = 0; i < unit_count; i++) {
        cargo_receipt_origin_proof_t proof = {0};
        cargo_receipt_origin_resolve_status_t resolved =
            cargo_receipt_resolve_local_origin(
                station, candidates[i].unit->pub, &proof);
        if (resolved == CARGO_RECEIPT_ORIGIN_RESOLVE_VERIFIED) {
            if (proof.event_type != CARGO_RECEIPT_ORIGIN_EVENT_CRAFT ||
                proof.craft_recipe_id !=
                    (uint16_t)RECIPE_LEGACY_MIGRATE ||
                proof.craft_input_count != 0 ||
                proof.output_semantics_version !=
                    CARGO_RECEIPT_ORIGIN_SEMANTICS_V1) {
                goto cleanup;
            }
            cargo_unit_t expected = *candidates[i].unit;
            expected.origin_station = 0u;
            uint8_t expected_wire[CARGO_UNIT_WIRE_SIZE];
            uint8_t proven_wire[CARGO_UNIT_WIRE_SIZE];
            cargo_unit_wire_pack(&expected, expected_wire);
            cargo_unit_wire_pack(
                &proof.output_cargo, proven_wire);
            if (memcmp(expected_wire, proven_wire,
                       sizeof(expected_wire)) != 0) {
                goto cleanup;
            }
            continue;
        }
        if (resolved ==
            CARGO_RECEIPT_ORIGIN_RESOLVE_TRANSFORM_NOT_FOUND) {
            candidates[i].needs_append = true;
            continue;
        }
        if (resolved ==
                CARGO_RECEIPT_ORIGIN_RESOLVE_HISTORY_UNAVAILABLE &&
            may_initialize) {
            candidates[i].needs_append = true;
            continue;
        }
        goto cleanup;
    }

    size_t cursor = 0;
    while (cursor < unit_count) {
        chain_payload_craft_t
            payloads[CHAIN_LOG_BATCH_MAX_EVENTS];
        chain_log_batch_event_t
            events[CHAIN_LOG_BATCH_MAX_EVENTS];
        size_t batch_count = 0;
        memset(payloads, 0, sizeof(payloads));
        memset(events, 0, sizeof(events));

        while (cursor < unit_count &&
               batch_count < CHAIN_LOG_BATCH_MAX_EVENTS) {
            legacy_cargo_anchor_candidate_t *candidate =
                &candidates[cursor++];
            if (!candidate->needs_append) continue;
            chain_payload_craft_t *payload =
                &payloads[batch_count];
            if (!chain_payload_craft_bind_output(
                    payload, NULL, 0, candidate->unit)) {
                goto cleanup;
            }
            events[batch_count] = (chain_log_batch_event_t){
                .type = CHAIN_EVT_CRAFT,
                .payload = payload,
                .payload_len = (uint16_t)sizeof(*payload),
            };
            batch_count++;
        }
        if (batch_count == 0) continue;
        chain_log_append_result_t appended =
            chain_log_emit_batch(
                w, station, events, batch_count);
        if (appended.status != CHAIN_LOG_APPEND_OK ||
            appended.event_count != (uint16_t)batch_count) {
            goto cleanup;
        }
    }

    /*
     * Do not stamp provenance metadata until every required append has
     * committed. If a later batch fails, the cargo remains byte-identical
     * and a retry can discover the already-authored earlier batch.
     */
    for (size_t i = 0; i < unit_count; i++)
        candidates[i].unit->origin_station = (uint8_t)station_idx;
    ok = true;

cleanup:
    free(candidates);
    return ok;
}

bool world_anchor_station_legacy_cargo_origins(
    world_t *w, int station_idx) {
    if (!w || station_idx < 0 ||
        station_idx >= w->station_count ||
        station_idx >= MAX_STATIONS ||
        !station_exists(&w->stations[station_idx])) {
        return false;
    }
    station_t *station = &w->stations[station_idx];
    size_t count = 0;
    for (uint16_t i = 0; i < station->manifest.count; i++) {
        if (station->manifest.units[i].recipe_id ==
            (uint16_t)RECIPE_LEGACY_MIGRATE) {
            count++;
        }
    }
    for (int p = 0; p < MAX_CARGO_PODS; p++) {
        cargo_pod_t *pod = &w->cargo_pods[p];
        if (!pod->active) continue;
        if (pod->has_shell_frame &&
            pod->shell_frame.recipe_id ==
                (uint16_t)RECIPE_LEGACY_MIGRATE &&
            pod->shell_frame.origin_station ==
                (uint8_t)station_idx) {
            count++;
        }
        for (uint16_t i = 0;
             i < pod->manifest_count &&
             i < CARGO_POD_MANIFEST_CAP; i++) {
            cargo_unit_t *unit = &pod->manifest_units[i];
            if (unit->recipe_id ==
                    (uint16_t)RECIPE_LEGACY_MIGRATE &&
                unit->origin_station ==
                    (uint8_t)station_idx) {
                count++;
            }
        }
    }
    if (count == 0) return true;

    cargo_unit_t **units = calloc(count, sizeof(*units));
    if (!units) return false;
    size_t at = 0;
    for (uint16_t i = 0; i < station->manifest.count; i++) {
        cargo_unit_t *unit = &station->manifest.units[i];
        if (unit->recipe_id ==
            (uint16_t)RECIPE_LEGACY_MIGRATE) {
            units[at++] = unit;
        }
    }
    for (int p = 0; p < MAX_CARGO_PODS; p++) {
        cargo_pod_t *pod = &w->cargo_pods[p];
        if (!pod->active) continue;
        if (pod->has_shell_frame &&
            pod->shell_frame.recipe_id ==
                (uint16_t)RECIPE_LEGACY_MIGRATE &&
            pod->shell_frame.origin_station ==
                (uint8_t)station_idx) {
            units[at++] = &pod->shell_frame;
        }
        for (uint16_t i = 0;
             i < pod->manifest_count &&
             i < CARGO_POD_MANIFEST_CAP; i++) {
            cargo_unit_t *unit = &pod->manifest_units[i];
            if (unit->recipe_id ==
                    (uint16_t)RECIPE_LEGACY_MIGRATE &&
                unit->origin_station ==
                    (uint8_t)station_idx) {
                units[at++] = unit;
            }
        }
    }
    bool anchored = at == count &&
        world_anchor_legacy_cargo_origins(
            w, station_idx, units, count);
    free(units);
    return anchored;
}

bool world_anchor_validated_legacy_cargo_origins(world_t *w) {
    if (!w) return false;
    int station_count = w->station_count;
    if (station_count > MAX_STATIONS) station_count = MAX_STATIONS;
    for (int station_idx = 0;
         station_idx < station_count; station_idx++) {
        station_t *station = &w->stations[station_idx];
        if (!station_exists(station)) continue;
        if (world_anchor_station_legacy_cargo_origins(
                w, station_idx)) {
            continue;
        }
        chain_log_health_set(
            station, CHAIN_HEALTH_FAILED, true,
            station->chain_event_count,
            station->chain_last_hash,
            "fresh legacy cargo origin anchoring failed");
        return false;
    }
    return true;
}

/* Genesis cargo origins + MOTD/tier events for the seeded stations.
 * Caller must invoke this only on a fresh world (no save loaded), AFTER
 * world_reset has set up station_authority. Calling it on a resumed world
 * would append duplicate genesis presentation events to an already-extended
 * chain. */
void world_seed_station_chain_genesis(world_t *w) {
    if (!world_anchor_validated_legacy_cargo_origins(w)) return;
    int n = w->station_count < SIGNAL_ROOT_STATION_COUNT
        ? w->station_count
        : SIGNAL_ROOT_STATION_COUNT;
    for (int s = 0; s < n; s++) {
        station_t *st = &w->stations[s];
        seed_station_motd_chain_events(w, st, s);
        chain_log_health_set(st,
                             st->chain_event_count > 0
                                 ? CHAIN_HEALTH_OK
                                 : CHAIN_HEALTH_EMPTY,
                             false, st->chain_event_count,
                             st->chain_last_hash,
                             st->chain_event_count > 0
                                 ? "fresh chain genesis authored"
                                 : "fresh chain has no events");
    }
}

static void world_seed_genesis_ship_assets(world_t *w) {
    if (!w) return;
    if (w->next_ship_asset_id == SHIP_ASSET_ID_NONE)
        w->next_ship_asset_id = 1;

    actor_principal_t station_owner = actor_principal_none();
    if (!actor_principal_from_station(w, 0, &station_owner)) return;
    (void)world_ship_asset_mint(
        w, HULL_CLASS_NPC_MINER, &station_owner,
        0, SHIP_ASSET_PROVENANCE_GENESIS, false, 0);
    (void)world_ship_asset_mint(
        w, HULL_CLASS_DRONE_TRACTOR, &station_owner,
        0, SHIP_ASSET_PROVENANCE_GENESIS, false, 0);
    if (!actor_principal_from_station(w, 1, &station_owner)) return;
    (void)world_ship_asset_mint(
        w, HULL_CLASS_DRONE_TRACTOR, &station_owner,
        1, SHIP_ASSET_PROVENANCE_GENESIS, false, 1);
    if (!actor_principal_from_station(w, 2, &station_owner)) return;
    ship_asset_t *helios_miner = world_ship_asset_mint(
        w, HULL_CLASS_NPC_MINER, &station_owner,
        2, SHIP_ASSET_PROVENANCE_GENESIS, false, 2);
    if (helios_miner) {
        /*
         * Helios is the advanced-beamworks endpoint in the starter
         * economy. Its station-owned industrial miner is the repeatable
         * physical Crystal source after Kepler's finite reserve is spent.
         * Player loaners are minted below and intentionally stay at L1.
         */
        helios_miner->stored_ship.mining_level = 2;
    }
    (void)world_ship_asset_mint(
        w, HULL_CLASS_DRONE_TRACTOR, &station_owner,
        2, SHIP_ASSET_PROVENANCE_GENESIS, false, 2);

    if (!actor_principal_from_station(w, 0, &station_owner)) return;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        (void)world_ship_asset_mint(
            w, HULL_CLASS_MINER, &station_owner,
            0, SHIP_ASSET_PROVENANCE_GENESIS, true, 0);
    }
    for (int s = 1; s < SIGNAL_ROOT_STATION_COUNT; s++) {
        if (!actor_principal_from_station(w, s, &station_owner)) return;
        for (int i = 0; i < 2; i++) {
            (void)world_ship_asset_mint(
                w, HULL_CLASS_MINER, &station_owner,
                s, SHIP_ASSET_PROVENANCE_GENESIS, true, s);
        }
    }
}

bool world_reseed_genesis_ship_assets(world_t *w) {
    if (!w || !world_validate_station_actor_ids(w)) return false;
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_asset_t *asset = &w->ship_assets[i];
        if (asset->active &&
            asset->provenance != SHIP_ASSET_PROVENANCE_GENESIS) {
            return false;
        }
    }
    for (int i = 0; i < MAX_SHIP_ASSETS; i++) {
        ship_cleanup(&w->ship_assets[i].stored_ship);
        memset(&w->ship_assets[i], 0,
               sizeof(w->ship_assets[i]));
    }
    for (int i = 0; i < MAX_NPC_SHIPS; i++)
        w->npc_ships[i].ship_asset_id = SHIP_ASSET_ID_NONE;
    for (int i = 0; i < MAX_PLAYERS; i++)
        w->players[i].ship_asset_id = SHIP_ASSET_ID_NONE;
    w->next_ship_asset_id = 1;
    world_seed_genesis_ship_assets(w);
    bool ok =
        ship_asset_claim_for_npc(w, 0, NPC_ROLE_MINER) &&
        ship_asset_claim_for_npc(w, 0, NPC_ROLE_TOW) &&
        ship_asset_claim_for_npc(w, 1, NPC_ROLE_TOW) &&
        ship_asset_claim_for_npc(w, 2, NPC_ROLE_MINER) &&
        ship_asset_claim_for_npc(w, 2, NPC_ROLE_TOW);
    world_refresh_station_hull_inventories(w);
    return ok;
}

void world_reset(world_t *w) {
    uint32_t seed = w->rng;  /* caller may pre-set seed; 0 = default */
    float *sig_buf = w->signal_cache.strength; /* preserve heap allocation */
    station_payout_receipt_t *payout_entries =
        w->payout_journal.entries;
    for (int i = 0; i < WORLD_SHIP_CAP; i++)
        ship_cleanup(&w->ships[i].component);
    for (int i = 0; i < MAX_SHIP_ASSETS; i++)
        ship_cleanup(&w->ship_assets[i].stored_ship);
    for (int i = 0; i < MAX_STATIONS; i++)
        station_cleanup(&w->stations[i]);
    free(payout_entries);
    spatial_grid_destroy(&w->asteroid_grid);
    memset(w, 0, sizeof(*w));
    w->signal_cache.strength = sig_buf; /* restore — signal_grid_build reuses it */
    /* Caller-supplied non-zero seed → reproducible (test fixtures, save
     * load with persisted belt_seed). The server's load_world_state()
     * pre-stamps a fresh wall-clock seed before calling world_reset on
     * a clean boot, so production sees a new belt_seed every restart;
     * tests get the deterministic 2037 fallback. The chain log replay
     * (highscore_replay_from_chain) treats prior worlds' on-disk logs
     * as orphans and rebuilds the leaderboard view from them, so
     * rotation never loses history. */
    w->rng = seed ? seed : 2037u;
    w->belt_seed = w->rng;  /* anchor for rock_pub derivation (#285) */
    w->next_delivery_shipment_id = 1;
    /* Wipe process-level nav scratch so a freshly-reset world doesn't
     * inherit stale path/nav-mesh state from a previously-run world.
     * Matters for test isolation when many world_t instances are reset
     * back-to-back in the same process. */
    nav_caches_reset();
    belt_field_init(&w->belt, w->belt_seed, BELT_SCALE);
    for (int i = 0; i < MAX_STATIONS; i++) {
        (void)station_manifest_bootstrap(&w->stations[i]);
        w->stations[i].hnn_experience_last_source_station = 0xffu;
    }
    /* Fixed player slots stay allocated even while disconnected. This keeps
     * controller views non-null without making them authoritative; connected
     * remains the actor-liveness gate and the component still lives only in
     * world.ships. NPC slots are allocated on spawn and recycled by generation. */
    for (int i = 0; i < MAX_PLAYERS; i++) {
        world_player_runtime_slot_reset(w, i);
        (void)world_player_ship_slot_activate(w, i);
    }

    /* --- Seeded-station identity (Layer B of #479) ---
     * Derive deterministic Ed25519 keypairs for seeded stations from
     * the world seed *before* any other identity logic runs, so
     * subsequent code (catalog save, signal_chain bootstrap, etc.) sees
     * stations with stable pubkeys. New seed → new pubkeys
     * → new chain log filenames; previous worlds' logs survive on
     * disk under their old pubkeys and feed the highscore replay. */
    for (int s = 0; s < SIGNAL_SEEDED_STATION_COUNT; s++) {
        station_authority_init_seeded(&w->stations[s], w->belt_seed,
                                       (uint32_t)s);
        chain_log_health_set(&w->stations[s], CHAIN_HEALTH_FRESH, false,
                             0, NULL, "fresh chain; not verified yet");
    }

    /* In-memory chain state is implicitly zero from the memset above.
     * Do NOT delete chain log files here — world_reset is called as
     * part of every load path before the saved belt_seed is restored,
     * so deleting the current-pubkey log file would clobber the saved
     * game's history. Fresh-world setup (true first boot, test
     * fixtures resetting state) calls world_chain_logs_reset()
     * explicitly after the seed is settled. */

    /* --- Stations ---
     *
     * Layout follows the cross-ring pair construction rule (see
     * shared/station_util.h::station_pair_neighbors): producers need
     * a HOPPER on an adjacent ring at the closest-canonical-angle
     * slot. A producer on ring N beams across the ring gap to its
     * paired hopper — the visual signature of every station.
     *
     * Layout principle: one HOPPER per producer, placed at the
     * cross-ring slot whose canonical angle is closest to the
     * producer's. Hoppers are NOT decorative — every hopper exists
     * because some producer paired with it. Starter stations bias
     * producers inward and use adjacent rings as readable staging belts.
     *   - Slot angles (zero rotation):
     *       ring 1 (3): 0°, 120°, 240°
     *       ring 2 (6): 0°, 60°, 120°, 180°, 240°, 300°
     *       ring 3 (9): 0°, 40°, 80°, 120°, 160°, 200°, 240°, 280°, 320°
     */
    w->next_station_id = 1; /* IDs start at 1; 0 = unassigned */
    w->stations[0].id = w->next_station_id++;
    snprintf(w->stations[0].name, sizeof(w->stations[0].name), "%s", "Prospect Refinery");
    w->stations[0].pos         = v2(0.0f, -2400.0f);
    w->stations[0].radius      = 40.0f;
    w->stations[0].dock_radius = 240.0f;
    /* Ore base prices are the smelt-payout floor when no TRACTOR contract
     * is active (sim_production.c smelt-payout reads station_buy_price for
     * the commodity). Never sold/bought as cargo — players don't carry
     * raw ore. */
    w->stations[0].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    w->stations[0].base_price[COMMODITY_CUPRITE_ORE] = 14.0f;
    w->stations[0].base_price[COMMODITY_CRYSTAL_ORE] = 18.0f;
    w->stations[0].base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    w->stations[0].base_price[COMMODITY_CUPRITE_INGOT] = 12.0f;
    w->stations[0].base_price[COMMODITY_CRYSTAL_INGOT] = 14.0f;
    w->stations[0].base_price[COMMODITY_REPAIR_KIT] = 1.0f;
    /* Finished-good price baselines if Prospect receives stock; its dock
     * imports repair kits rather than shipyard kit-fab inputs. */
    w->stations[0].base_price[COMMODITY_FRAME]          = 2.0f;
    w->stations[0].base_price[COMMODITY_LASER_MODULE]   = 16.0f;
    w->stations[0].base_price[COMMODITY_TRACTOR_MODULE] = 18.0f;
    w->stations[0].base_price[COMMODITY_ENGINE_MODULE]  = 24.0f;
    w->stations[0].signal_range = 9000.0f;
    /* Ring 1: dock + relay + ferrite furnace (tagged FERRITE_INGOT). */
    add_module_at(&w->stations[0], MODULE_DOCK,         1, 0);
    add_module_at(&w->stations[0], MODULE_SIGNAL_RELAY, 1, 1);
    add_furnace_for(&w->stations[0], 1, 2, COMMODITY_FERRITE_INGOT);
    /* Ring 2: ferrite-ore intake at slot 4 (240°, cross-ring opposite
     * the furnace at ring 1 slot 2). Folded frame pods are packaging stock:
     * the furnace tractors them directly as shell supply, so Prospect does
     * not need a separate visible frame hopper. */
    add_hopper_for(&w->stations[0], 2, 4, COMMODITY_FERRITE_ORE);
    w->stations[0].arm_count = 3;
    /* Drift bias on ring 2 — under the all-passive Slice 1.5a dynamics
     * this is the per-ring ambient torque. Ring 1 co-rotates via the
     * cross-ring spoke spring. Prospect has light spoke load (one
     * input + one output spoke) so ring 1 lags noticeably behind. */
    w->stations[0].arm_speed[1] = STATION_RING_SPEED;
    rebuild_station_services(&w->stations[0]);
    /* Stations are sovereign currency issuers. Net issuance is derived
     * from -Σ(ledger.balance) via station_credit_pool(); conservation
     * is structural. No initial pool seed — issuance starts at 0 and
     * floats freely as miners get paid and players spend back. */
    snprintf(w->stations[0].station_slug, sizeof(w->stations[0].station_slug), "prospect");
    snprintf(w->stations[0].currency_name, sizeof(w->stations[0].currency_name), "prospect vouchers");
    station_faction_seed_station(&w->stations[0], 0);
    snprintf(w->stations[0].hail_message, sizeof(w->stations[0].hail_message),
             "Prospect Refinery. Inner basin smelting. Tow ferrite to the furnace.");
    snprintf(w->stations[0].miner_chatter[0], sizeof(w->stations[0].miner_chatter[0]), "Prospect says keep it small.");
    snprintf(w->stations[0].miner_chatter[1], sizeof(w->stations[0].miner_chatter[1]), "Furnace wants ferrite.");
    snprintf(w->stations[0].hauler_chatter[0], sizeof(w->stations[0].hauler_chatter[0]), "Prospect load secured.");
    snprintf(w->stations[0].hauler_chatter[1], sizeof(w->stations[0].hauler_chatter[1]), "Tow line clean.");
    snprintf(w->stations[0].rati_hail_message, sizeof(w->stations[0].rati_hail_message),
             "RATi-grade ore confirmed. Prospect has your signature on the log.");

    w->stations[1].id = w->next_station_id++;
    snprintf(w->stations[1].name, sizeof(w->stations[1].name), "%s", "Kepler Yard");
    w->stations[1].pos         = v2(0.0f, 2400.0f);
    w->stations[1].radius      = 36.0f;
    w->stations[1].dock_radius = 240.0f;
    w->stations[1].signal_range = 8500.0f;
    /* Smelt-payout floor (see Prospect comment above). */
    w->stations[1].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    w->stations[1].base_price[COMMODITY_CUPRITE_ORE] = 14.0f;
    w->stations[1].base_price[COMMODITY_CRYSTAL_ORE] = 18.0f;
    w->stations[1].base_price[COMMODITY_FERRITE_INGOT] = 10.0f;
    w->stations[1].base_price[COMMODITY_FRAME] = 2.0f;
    w->stations[1].base_price[COMMODITY_REPAIR_KIT] = 1.0f;
    /* Kepler imports laser/tractor modules for its shipyard kit fab. */
    w->stations[1].base_price[COMMODITY_LASER_MODULE]   = 16.0f;
    w->stations[1].base_price[COMMODITY_TRACTOR_MODULE] = 18.0f;
    w->stations[1].base_price[COMMODITY_ENGINE_MODULE]  = 24.0f;
    /* Ring 1: dock + relay + shipyard. The shipyard sits on the inner
     * ring so its three input hoppers can read as a compact ring-2
     * staging belt instead of being buried on the outer hull. */
    add_module_at(&w->stations[1], MODULE_DOCK,         1, 0);
    add_module_at(&w->stations[1], MODULE_SIGNAL_RELAY, 1, 1);
    add_module_at(&w->stations[1], MODULE_SHIPYARD,     1, 2); /* needs FRAME, LASER, TRACTOR */
    /* Ring 2: frame press + shipyard input hoppers. Frame sits on the
     * shipyard's centerline; laser/tractor flank it. */
    add_module_at(&w->stations[1], MODULE_FRAME_PRESS,  2, 0); /* needs FERRITE_INGOT */
    add_hopper_for(&w->stations[1], 2, 3, COMMODITY_LASER_MODULE);   /* feeds SHIPYARD    */
    add_hopper_for(&w->stations[1], 2, 4, COMMODITY_FRAME);          /* frame output + shipyard input */
    add_hopper_for(&w->stations[1], 2, 5, COMMODITY_TRACTOR_MODULE); /* feeds SHIPYARD    */
    add_hopper_for(&w->stations[1], 2, 2, COMMODITY_ENGINE_MODULE);  /* imported engine staging */
    /* Ring 3: ferrite-ingot hopper feeding the frame press, plus the
     * second shipyard gantry that unlocks station-module scaffold
     * fabrication. A single yard is enough for hull commissions; two
     * active yards mean Kepler can build external station modules. */
    add_hopper_for(&w->stations[1], 3, 0, COMMODITY_FERRITE_INGOT);
    add_module_at(&w->stations[1], MODULE_SHIPYARD, 3, 4);
    w->stations[1].arm_count = 3;
    w->stations[1].arm_speed[1] = STATION_RING_SPEED; /* ring 2 drift bias */
    rebuild_station_services(&w->stations[1]);
    snprintf(w->stations[1].station_slug, sizeof(w->stations[1].station_slug), "kepler");
    snprintf(w->stations[1].currency_name, sizeof(w->stations[1].currency_name), "kepler bonds");
    station_faction_seed_station(&w->stations[1], 1);
    snprintf(w->stations[1].hail_message, sizeof(w->stations[1].hail_message),
             "Kepler Yard. Fabrication and scaffold kits. Rebuild the Helios corridor.");
    snprintf(w->stations[1].miner_chatter[0], sizeof(w->stations[1].miner_chatter[0]), "Kepler wants clean ingots.");
    snprintf(w->stations[1].miner_chatter[1], sizeof(w->stations[1].miner_chatter[1]), "Frame stock running low.");
    snprintf(w->stations[1].hauler_chatter[0], sizeof(w->stations[1].hauler_chatter[0]), "Frames inbound.");
    snprintf(w->stations[1].hauler_chatter[1], sizeof(w->stations[1].hauler_chatter[1]), "Yard manifest updated.");
    snprintf(w->stations[1].rati_hail_message, sizeof(w->stations[1].rati_hail_message),
             "That RATi ore just made the yard stop talking. Logged and paid.");

    w->stations[2].id = w->next_station_id++;
    snprintf(w->stations[2].name, sizeof(w->stations[2].name), "%s", "Helios Works");
    w->stations[2].pos         = v2(0.0f, 15000.0f);
    w->stations[2].radius      = 36.0f;
    w->stations[2].dock_radius = 240.0f;
    /* Helios used to sit at the far end of a boosted relay corridor.
     * The local station still works, but the intervening boosters are
     * gone, leaving a low-signal run through Blackglass territory. */
    w->stations[2].signal_range = 4500.0f;
    /* Smelt-payout floor (see Prospect comment above). */
    w->stations[2].base_price[COMMODITY_FERRITE_ORE] = 10.0f;
    w->stations[2].base_price[COMMODITY_CUPRITE_ORE] = 14.0f;
    w->stations[2].base_price[COMMODITY_CRYSTAL_ORE] = 18.0f;
    w->stations[2].base_price[COMMODITY_CUPRITE_INGOT] = 12.0f;
    w->stations[2].base_price[COMMODITY_CRYSTAL_INGOT] = 14.0f;
    w->stations[2].base_price[COMMODITY_LASER_MODULE] = 16.0f;
    w->stations[2].base_price[COMMODITY_TRACTOR_MODULE] = 18.0f;
    w->stations[2].base_price[COMMODITY_ENGINE_MODULE] = 24.0f;
    w->stations[2].base_price[COMMODITY_REPAIR_KIT] = 1.0f;
    /* Helios imports frames for its shipyard kit fab. */
    w->stations[2].base_price[COMMODITY_FRAME]          = 2.0f;
    /* No ferrite ingots produced or imported here. Helios specializes in
     * crystal plus cuprite; the ferrite-ingot
     * pipeline stays Prospect's. */
    w->stations[2].base_price[COMMODITY_FERRITE_INGOT]  = 0.0f;
    /* Producers spread across all three rings; commodity-tagged
     * hoppers feed them all. */
    /* Ring 1: dock + relay + first crystal furnace. Crystal now takes
     * two crystal furnace passes: raw crystal becomes an intermediate
     * fragment here, then the other crystal furnace finishes it. */
    add_module_at(&w->stations[2], MODULE_DOCK,         1, 0);
    add_module_at(&w->stations[2], MODULE_SIGNAL_RELAY, 1, 1);
    add_furnace_for(&w->stations[2], 1, 2, COMMODITY_CRYSTAL_INGOT);
    /* Ring 2: fabs + paired ingot hoppers + shipyard. Smelter beams
     * require the ore hopper on an adjacent ring, so cuprite/crystal ore
     * intakes live between the ring-1/ring-3 furnaces they feed. */
    add_module_at(&w->stations[2], MODULE_LASER_FAB,    2, 0);
    add_hopper_for(&w->stations[2], 2, 1, COMMODITY_CRYSTAL_INGOT);
    add_module_at(&w->stations[2], MODULE_SHIPYARD,     2, 2); /* needs FRAME, LASER, TRACTOR */
    add_hopper_for(&w->stations[2], 2, 3, COMMODITY_CRYSTAL_ORE);
    add_hopper_for(&w->stations[2], 2, 4, COMMODITY_CUPRITE_ORE);
    add_module_at(&w->stations[2], MODULE_TRACTOR_FAB,  2, 5);
    add_module_at(&w->stations[2], MODULE_ENGINE_FAB,   3, 0);
    /* Ring 3: 2 more furnaces (crystal + cuprite output) plus frame /
     * cuprite-ingot / laser / tractor module hoppers for the ring-2 fabs
     * and shipyard. The second shipyard gantry gives Helios enough
     * industrial capacity to fabricate station-module scaffolds under
     * the two-yard rule. The two crystal furnaces share the ring-2 crystal
     * ore intake; the ring-3 cuprite furnace uses the cuprite intake. */
    add_module_at(&w->stations[2], MODULE_SHIPYARD, 3, 1);
    add_hopper_for(&w->stations[2], 3, 2, COMMODITY_LASER_MODULE);   /* LASER_FAB output + shipyard input */
    add_hopper_for(&w->stations[2], 3, 3, COMMODITY_FRAME);          /* feeds SHIPYARD */
    add_furnace_for(&w->stations[2],   3, 4, COMMODITY_CRYSTAL_INGOT);
    add_hopper_for(&w->stations[2], 3, 5, COMMODITY_CUPRITE_INGOT);
    add_furnace_for(&w->stations[2],   3, 6, COMMODITY_CUPRITE_INGOT);
    add_hopper_for(&w->stations[2], 3, 7, COMMODITY_TRACTOR_MODULE); /* TRACTOR_FAB output + shipyard input */
    add_hopper_for(&w->stations[2], 3, 8, COMMODITY_ENGINE_MODULE);  /* ENGINE_FAB output + shipyard input */
    w->stations[2].arm_count = 3;
    w->stations[2].arm_speed[0] = STATION_RING_SPEED;
    w->stations[2].arm_speed[1] = STATION_RING_SPEED;
    w->stations[2].arm_speed[2] = STATION_RING_SPEED;
    rebuild_station_services(&w->stations[2]);
    snprintf(w->stations[2].station_slug, sizeof(w->stations[2].station_slug), "helios");
    snprintf(w->stations[2].currency_name, sizeof(w->stations[2].currency_name), "helios credits");
    station_faction_seed_station(&w->stations[2], 2);
    snprintf(w->stations[2].hail_message, sizeof(w->stations[2].hail_message),
             "Helios Works. Advanced smelting beyond the broken corridor.");
    snprintf(w->stations[2].miner_chatter[0], sizeof(w->stations[2].miner_chatter[0]), "Helios wants premium ore.");
    snprintf(w->stations[2].miner_chatter[1], sizeof(w->stations[2].miner_chatter[1]), "Corridor signal is still failing.");
    snprintf(w->stations[2].hauler_chatter[0], sizeof(w->stations[2].hauler_chatter[0]), "Helios shipment bright.");
    snprintf(w->stations[2].hauler_chatter[1], sizeof(w->stations[2].hauler_chatter[1]), "Crossing Blackglass gap.");
    snprintf(w->stations[2].rati_hail_message, sizeof(w->stations[2].rati_hail_message),
             "RATi-grade delivery received. Helios will remember the callsign.");

    world_ensure_seeded_freeport(w);

    /* Genesis MOTD + tier events used to be emitted here, but doing so
     * on every world_reset corrupted the chain log: load_world_state
     * calls world_reset BEFORE world_load restores the saved seed, so
     * MOTDs landed at the default-2037 station pubkey's file with
     * prev_hash=0 every restart, breaking that chain forever. Seeding
     * is now triggered explicitly on the fresh-world boot path
     * (load_world_state and local_server_init) via
     * world_seed_station_chain_genesis. */

    rebuild_signal_chain(w);

    /* --- Initial asteroid field: materialize terrain chunks near stations --- */
    {
        int slot = 0;
        int budget = FIELD_ASTEROID_TARGET; /* leave headroom for fracture children */
        for (int s = 0; s < SIGNAL_ROOT_STATION_COUNT && slot < budget; s++) {
            vec2 sp = w->stations[s].pos;
            int32_t scx, scy;
            chunk_coord(sp.x, sp.y, &scx, &scy);
            int r = 8; /* ~3200u radius in chunks */
            for (int dy = -r; dy <= r && slot < budget; dy++) {
                for (int dx = -r; dx <= r && slot < budget; dx++) {
                    int32_t cx = scx + dx;
                    int32_t cy = scy + dy;
                    chunk_asteroid_t rocks[CHUNK_MAX_ASTEROIDS];
                    int count = chunk_generate(&w->belt, w->belt_seed, cx, cy,
                                                rocks, CHUNK_MAX_ASTEROIDS);
                    for (int ri = 0; ri < count && slot < budget; ri++) {
                        materialize_asteroid(w, slot, &rocks[ri], cx, cy, (uint16_t)ri);
                        slot++;
                    }
                }
            }
        }
    }

    /* --- NPC ships: seed resident station drones.
     * Prospect and Helios get one LM miner plus one TM tug because they
     * have raw-ore work. Kepler is a yard, so it starts with only the tug;
     * seeding a miner there leaves a visible idle hull with no ore loop. */
    /* Seed the starter industrial roster immediately. The respawn loop
     * drip-fills losses later, but reset must start with the documented
     * inter-station chain online so tests and fresh worlds do not wait
     * through staggered replacement timers. */
    {
        (void)world_ensure_station_actor_ids(w);
        world_seed_genesis_ship_assets(w);
        (void)ship_asset_claim_for_npc(w, 0, NPC_ROLE_MINER);
        (void)ship_asset_claim_for_npc(w, 0, NPC_ROLE_TOW);
        (void)ship_asset_claim_for_npc(w, 1, NPC_ROLE_TOW);
        (void)ship_asset_claim_for_npc(w, 2, NPC_ROLE_MINER);
        (void)ship_asset_claim_for_npc(w, 2, NPC_ROLE_TOW);
    }

    (void)world_ensure_starter_frame_pods(w);
    (void)world_ensure_starter_laser_module_reserve(w);
    /* A small sealed propulsion reserve bootstraps replacement workers while
     * Helios's new physical Engine Fab pipeline spins up. It is ordinary
     * manifest cargo and is consumed by the same shipyard BOM as later output. */
    {
        static const uint8_t kepler_origin[8] =
            { 'K','E','P','E','N','G','v','1' };
        static const uint8_t helios_origin[8] =
            { 'H','E','L','E','N','G','v','1' };
        (void)station_finished_mint(
            &w->stations[1], COMMODITY_ENGINE_MODULE, 8, kepler_origin);
        (void)station_finished_mint(
            &w->stations[2], COMMODITY_ENGINE_MODULE, 8, helios_origin);
    }
    (void)world_ensure_starter_mining_refit_work_order(w);
    world_refresh_station_physical_inventories(w);

    /* Bootstrap each station's per-ring angular velocity to its drift
     * bias. Under the all-passive Slice 1.5a dynamics, omega ramps to
     * (arm_speed * RING_DRIVE_BIAS_K / RING_DRAG_MU) over a ~1.7s time
     * constant. Pre-loading omega = arm_speed avoids a visible "spin
     * up" transient on world_reset and keeps the legacy steady-state
     * (omega == arm_speed when BIAS_K == DRAG_MU). */
    for (int s = 0; s < MAX_STATIONS; s++) {
        for (int r = 0; r < MAX_ARMS; r++) {
            w->stations[s].arm_omega[r] = w->stations[s].arm_speed[r];
        }
    }

    /* Precompute station nav meshes now that geometry is finalized. */
    station_rebuild_all_nav(w);

    /* Cold-start local gossip bootstrap — see gossip.h for the
     * long-form rationale. This refreshes station-local pressure
     * without broadcasting peer-station contracts. */
    gossip_bootstrap_world_stations(w);

    SIM_LOG("[sim] world reset complete (%d asteroids, starter NPC roster seeded)\n",
            FIELD_ASTEROID_TARGET);
}

/* ================================================================== */
/* Layer A.2 of #479 — pubkey registry                                */
/* ================================================================== */

static bool secure_bytes_nonzero(const uint8_t *bytes, size_t len) {
    if (!bytes || len == 0) return false;
    uint8_t any = 0;
    for (size_t i = 0; i < len; i++) any |= bytes[i];
    return any != 0;
}

static bool pubkey_is_zero(const uint8_t pk[32]) {
    return !secure_bytes_nonzero(pk, 32);
}

static bool registry_binding_has_live_finalized_player(
    const world_t *w,
    const uint8_t pubkey[32],
    const uint8_t session_token[8]) {
    if (!w || !pubkey || !session_token ||
        pubkey_is_zero(pubkey) ||
        !secure_bytes_nonzero(session_token, 8)) {
        return false;
    }
    for (int p = 0; p < MAX_PLAYERS; p++) {
        const server_player_t *sp = &w->players[p];
        if (!server_player_has_live_session(sp) ||
            !server_player_can_use_pubkey_persistence(sp) ||
            !sp->pubkey_identity_finalized) {
            continue;
        }
        if (memcmp(sp->pubkey, pubkey, 32) == 0 &&
            memcmp(sp->session_token, session_token, 8) == 0) {
            return true;
        }
    }
    return false;
}

int registry_lookup_by_pubkey(const world_t *w, const uint8_t pubkey[32]) {
    if (!w || !pubkey || pubkey_is_zero(pubkey)) return -1;
    for (int r = 0; r < MAX_PLAYERS; r++) {
        if (!w->pubkey_registry[r].in_use) continue;
        if (memcmp(w->pubkey_registry[r].pubkey, pubkey, 32) != 0) continue;
        /* Find the player slot owning this session_token. */
        const uint8_t *tok = w->pubkey_registry[r].session_token;
        for (int p = 0; p < MAX_PLAYERS; p++) {
            const server_player_t *sp = &w->players[p];
            if (!server_player_has_live_session(sp) ||
                !server_player_can_use_pubkey_persistence(sp) ||
                !sp->pubkey_identity_finalized) {
                continue;
            }
            if (memcmp(sp->pubkey, pubkey, 32) != 0) continue;
            if (memcmp(sp->session_token, tok, 8) == 0) return p;
        }
        /* Keep scanning: a corrupt/legacy duplicate key row must not let a
         * stale earlier token hide a later live exact binding. Registration
         * canonicalizes duplicates when this identity next binds. */
    }
    return -1;
}

bool registry_register_pubkey(world_t *w, const uint8_t pubkey[32],
                              const uint8_t session_token[8]) {
    if (!w || !pubkey || !session_token) return false;
    if (pubkey_is_zero(pubkey) ||
        !secure_bytes_nonzero(session_token, 8)) {
        return false;
    }
    /* Already registered? Update one canonical row and erase duplicate key
     * rows (handles reconnect token rotation and legacy/corrupt saves). */
    int canonical = -1;
    for (int r = 0; r < MAX_PLAYERS; r++) {
        if (!w->pubkey_registry[r].in_use) continue;
        if (memcmp(w->pubkey_registry[r].pubkey, pubkey, 32) != 0) continue;
        if (canonical < 0) {
            canonical = r;
            memcpy(w->pubkey_registry[r].session_token,
                   session_token, 8);
        } else {
            memset(&w->pubkey_registry[r], 0,
                   sizeof(w->pubkey_registry[r]));
        }
    }
    if (canonical >= 0)
        return true;
    /* Fresh: take the first free slot. */
    for (int r = 0; r < MAX_PLAYERS; r++) {
        if (w->pubkey_registry[r].in_use) continue;
        memcpy(w->pubkey_registry[r].pubkey, pubkey, 32);
        memcpy(w->pubkey_registry[r].session_token, session_token, 8);
        w->pubkey_registry[r].in_use = true;
        return true;
    }
    /* The registry is a bounded live-identity index, not an append-only
     * history. Reclaim only an entry whose exact verified identity is no
     * longer live; active finalized identities are never evicted. */
    for (int r = 0; r < MAX_PLAYERS; r++) {
        if (registry_binding_has_live_finalized_player(
                w, w->pubkey_registry[r].pubkey,
                w->pubkey_registry[r].session_token)) {
            continue;
        }
        memset(&w->pubkey_registry[r], 0,
               sizeof(w->pubkey_registry[r]));
        memcpy(w->pubkey_registry[r].pubkey, pubkey, 32);
        memcpy(w->pubkey_registry[r].session_token, session_token, 8);
        w->pubkey_registry[r].in_use = true;
        return true;
    }
    return false;
}

int server_find_session_reattach_slot(
    const world_t *w,
    int player_idx,
    bool *out_identity_conflict) {
    if (out_identity_conflict) *out_identity_conflict = false;
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS) {
        return -1;
    }
    const server_player_t *incoming = &w->players[player_idx];
    const uint8_t *session_token = incoming->session_token;
    if (!secure_bytes_nonzero(session_token, 8)) return -1;

    bool incoming_verified =
        server_player_can_use_pubkey_persistence(incoming);
    bool incoming_anonymous =
        incoming->session_ready && !incoming->pubkey_set;
    if (!incoming_verified && !incoming_anonymous) return -1;

    int grace_duplicate = -1;
    int active_duplicate = -1;
    bool identity_conflict = false;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (i == player_idx) continue;
        const server_player_t *sp = &w->players[i];
        if (!server_player_has_live_session(sp)) continue;
        if (memcmp(sp->session_token, session_token, 8) != 0) continue;

        bool source_verified =
            server_player_can_use_pubkey_persistence(sp) &&
            sp->pubkey_identity_finalized;
        bool source_anonymous = !sp->pubkey_set;
        bool compatible =
            (incoming_anonymous && source_anonymous) ||
            (incoming_verified && source_verified &&
             memcmp(incoming->pubkey, sp->pubkey, 32) == 0);
        if (!compatible) {
            identity_conflict = true;
            continue;
        }
        if (sp->grace_period) {
            if (grace_duplicate < 0) grace_duplicate = i;
        } else if (active_duplicate < 0) {
            active_duplicate = i;
        }
    }
    if (identity_conflict) {
        if (out_identity_conflict) *out_identity_conflict = true;
        return -1;
    }
    return grace_duplicate >= 0 ? grace_duplicate : active_duplicate;
}

bool server_player_can_use_pubkey_persistence(const server_player_t *sp) {
    if (!sp) return false;
    return sp->session_ready &&
           sp->pubkey_set &&
           sp->pubkey_proof_ok &&
           sp->pubkey_challenge_consumed &&
           !pubkey_is_zero(sp->pubkey);
}

bool server_player_copy_verified_pubkey(
    const server_player_t *sp,
    uint8_t out[32]) {
    if (!out) return false;
    if (!server_player_can_use_pubkey_persistence(sp)) {
        memset(out, 0, 32);
        return false;
    }
    memcpy(out, sp->pubkey, 32);
    return true;
}

bool server_finalize_pubkey_identity(world_t *w, int player_idx) {
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS) return false;
    server_player_t *sp = &w->players[player_idx];
    if (!server_player_can_use_pubkey_persistence(sp) ||
        !secure_bytes_nonzero(
            sp->session_token, sizeof(sp->session_token))) {
        return false;
    }
    if (!registry_register_pubkey(w, sp->pubkey, sp->session_token))
        return false;
    /*
     * The legacy ledger still has an explicit, bounded token-to-key
     * migration. Durable hull/build ownership never does: bearer sessions
     * are quarantined at the world-save boundary and cannot be promoted
     * into principal authority.
     */
    if (!world_migrate_legacy_ledger_to_pubkey(
            w, sp->session_token, sp->pubkey)) {
        return false;
    }
    sp->pubkey_identity_finalized = true;
    actor_principal_t player = actor_principal_none();
    if (actor_principal_from_verified_player(sp, &player)) {
        ship_asset_t *loan = world_ship_asset_by_id(w, sp->ship_asset_id);
        if (loan && loan->loaner && loan->owner_principal.kind == ACTOR_PRINCIPAL_STATION &&
            loan->status == SHIP_ASSET_STATUS_ASSIGNED &&
            loan->operator_kind == SHIP_ASSET_OPERATOR_PLAYER &&
            loan->operator_slot == player_idx) {
            if (loan->borrower_principal.kind != ACTOR_PRINCIPAL_NONE &&
                !actor_principal_equal(&loan->borrower_principal, &player)) return false;
            loan->borrower_principal = player;
        }
        for (int i = 0; i < MAX_CARGO_PODS; i++) {
            cargo_pod_t *pod = &w->cargo_pods[i];
            if (!pod->active ||
                pod->tow_owner_quarantine_record_id != 0 ||
                pod->tow_owner_principal.kind !=
                    ACTOR_PRINCIPAL_UNATTRIBUTED) {
                continue;
            }
            entity_ref_t target = world_entity_ref_for_slot(
                w, ENTITY_KIND_CARGO_POD, i, -1);
            const tow_link_t *link =
                world_tow_link_for_target_const(w, target);
            if (link &&
                link->profile == TOW_PROFILE_SHIP_POD &&
                entity_ref_equal(
                    link->source, sp->ship_ref)) {
                pod->tow_owner_principal = player;
            }
        }
    }
    world_cargo_pod_refresh_owner_projections(w);
    return true;
}

bool server_parse_session_message(const uint8_t *data, int len,
                                  server_session_message_t *out) {
    if (!data || !out ||
        (len != 9 &&
         len != SESSION_MSG_PROTOCOL_OFFSET &&
         len != SESSION_MSG_SIZE)) {
        return false;
    }
    if (data[0] != NET_MSG_SESSION) return false;
    memset(out, 0, sizeof(*out));
    memcpy(out->token, &data[1], 8);
    if (len >= 16) {
        memcpy(out->callsign, &data[9], 7);
        out->callsign[7] = '\0';
        out->has_callsign = true;
    }
    if (len >= SESSION_MSG_SIZE) {
        out->protocol_version =
            read_u16_le(&data[SESSION_MSG_PROTOCOL_OFFSET]);
        out->has_protocol_version = true;
    }
    return true;
}

bool server_session_protocol_compatible(
    const server_session_message_t *msg) {
    return msg && msg->has_protocol_version &&
        msg->protocol_version == SIGNAL_PROTOCOL_VERSION;
}

bool server_apply_session_message(world_t *w, int player_idx,
                                  const server_session_message_t *msg) {
    if (!w || !msg || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_idx];
    if (sp->session_ready) return false;
    if (!secure_bytes_nonzero(msg->token, sizeof(msg->token))) return false;
    memcpy(sp->session_token, msg->token, 8);
    sp->session_ready = true;
    if (msg->has_callsign) {
        memcpy(sp->callsign, msg->callsign, sizeof(sp->callsign));
        sp->callsign[sizeof(sp->callsign) - 1] = '\0';
    }
    sp->last_input_action_id = 0;
    sp->last_input_action_id_valid = false;
    sp->pending_action_result_valid = false;
    server_player_clear_transient_input(sp);
    return true;
}

bool server_player_start_generated_session(server_player_t *sp) {
    if (!sp) return false;

    /* Do not publish a connected/session-ready player until every token byte
     * has been produced successfully. The shared wrapper clears partial
     * output; repeat the boundary clear here so callers never observe stale
     * identity state from a reused slot. */
    sp->connected = false;
    server_player_clear_live_session_identity(sp);
    sp->grace_period = false;
    sp->grace_timer = 0.0f;
    if (!signal_crypto_random_bytes(sp->session_token,
                                    sizeof(sp->session_token)) ||
        !secure_bytes_nonzero(sp->session_token,
                              sizeof(sp->session_token))) {
        memset(sp->session_token, 0, sizeof(sp->session_token));
        sp->session_ready = false;
        return false;
    }
    sp->session_ready = true;
    sp->connected = true;
    return true;
}

bool server_finalize_generated_bot_identity(
    world_t *w, int player_idx,
    uint32_t logical_bot_ordinal) {
    static const uint8_t domain[] =
        "SIGNAL-server-bot-player-v1";
    if (!w || player_idx < 0 ||
        player_idx >= MAX_PLAYERS ||
        logical_bot_ordinal >= MAX_PLAYERS) {
        return false;
    }
    server_player_t *sp =
        &w->players[player_idx];
    if (sp->id != (uint8_t)player_idx ||
        !sp->connected || !sp->session_ready ||
        sp->pubkey_set ||
        sp->pubkey_identity_finalized ||
        !secure_bytes_nonzero(
            sp->session_token,
            sizeof(sp->session_token))) {
        return false;
    }

    /*
     * Seeded station zero is the stable server-operator trust root already
     * rederived on every load. Hashing its private runtime material keeps the
     * bot key unavailable to clients while the logical ordinal makes it
     * independent of runtime slot occupancy and station topology.
     */
    const station_t *root =
        &w->stations[0];
    if (!station_exists(root) ||
        !secure_bytes_nonzero(
            root->station_secret,
            sizeof(root->station_secret))) {
        return false;
    }
    uint8_t ordinal_le[4] = {
        (uint8_t)(logical_bot_ordinal & 0xffu),
        (uint8_t)((logical_bot_ordinal >> 8) &
                  0xffu),
        (uint8_t)((logical_bot_ordinal >> 16) &
                  0xffu),
        (uint8_t)((logical_bot_ordinal >> 24) &
                  0xffu),
    };
    uint8_t seed[32] = {0};
    uint8_t pubkey[32] = {0};
    uint8_t secret[64] = {0};
    sha256_ctx_t hash;
    sha256_init(&hash);
    sha256_update(&hash, root->station_secret,
                  sizeof(root->station_secret));
    sha256_update(&hash, domain,
                  sizeof(domain) - 1u);
    sha256_update(&hash, ordinal_le,
                  sizeof(ordinal_le));
    sha256_final(&hash, seed);
    signal_crypto_keypair_from_seed(
        seed, pubkey, secret);

    bool duplicate_live = false;
    for (int other_idx = 0;
         other_idx < MAX_PLAYERS; other_idx++) {
        if (other_idx == player_idx) continue;
        const server_player_t *other =
            &w->players[other_idx];
        if (!server_player_has_live_session(other) ||
            !server_player_can_use_pubkey_persistence(other) ||
            !other->pubkey_identity_finalized) {
            continue;
        }
        if (memcmp(other->pubkey, pubkey,
                   sizeof(pubkey)) == 0) {
            duplicate_live = true;
            break;
        }
    }
    if (duplicate_live ||
        !secure_bytes_nonzero(pubkey,
                              sizeof(pubkey))) {
        signal_memzero_explicit(
            secret, sizeof(secret));
        signal_memzero_explicit(seed, sizeof(seed));
        signal_memzero_explicit(
            pubkey, sizeof(pubkey));
        signal_memzero_explicit(
            &hash, sizeof(hash));
        return false;
    }

    memcpy(sp->pubkey, pubkey,
           sizeof(sp->pubkey));
    sp->pubkey_set = true;
    /*
     * This path is callable only by the authoritative server after it creates
     * the bot's private session. It is the internal equivalent of a completed
     * client challenge, not a bypass reachable from network messages.
     */
    sp->pubkey_proof_ok = true;
    sp->pubkey_challenge_consumed = true;
    bool finalized =
        server_finalize_pubkey_identity(
            w, player_idx);
    if (!finalized)
        (void)server_player_abandon_pending_pubkey_identity(sp);

    signal_memzero_explicit(
        secret, sizeof(secret));
    signal_memzero_explicit(seed, sizeof(seed));
    signal_memzero_explicit(
        pubkey, sizeof(pubkey));
    signal_memzero_explicit(
        &hash, sizeof(hash));
    return finalized;
}

static void server_reset_pubkey_challenge(server_player_t *sp);

bool server_dispatch_register_pubkey_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_pubkey_register_result_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS)
        return false;
    if (len != REGISTER_PUBKEY_MSG_SIZE ||
        data[0] != NET_MSG_REGISTER_PUBKEY) {
        return false;
    }

    server_player_t *sp = &w->players[player_idx];
    const uint8_t *pk = &data[1];
    if (!sp->connected || pubkey_is_zero(pk)) return false;
    bool same_pubkey = sp->pubkey_set && memcmp(sp->pubkey, pk, 32) == 0;
    if (out) {
        out->same_pubkey = same_pubkey;
        memcpy(out->pubkey, pk, 32);
    }
    if (sp->pubkey_set) {
        if (!same_pubkey) {
            if (out) out->conflicting_pubkey = true;
            return false;
        }
        if (out) out->accepted = true;
        return true;
    }

    server_reset_pubkey_challenge(sp);
    memcpy(sp->pubkey, pk, 32);
    sp->pubkey_set = true;
    sp->pubkey_proof_ok = false;
    sp->pubkey_identity_finalized = false;
    if (out) out->accepted = true;
    return true;
}

static void server_reset_pubkey_challenge(server_player_t *sp) {
    if (!sp) return;
    memset(sp->pubkey_challenge, 0, sizeof(sp->pubkey_challenge));
    memset(sp->pubkey_proof_transcript, 0,
           sizeof(sp->pubkey_proof_transcript));
    sp->pubkey_challenge_issued = false;
    sp->pubkey_challenge_consumed = false;
}

bool server_issue_pubkey_challenge(
    world_t *w,
    int player_idx,
    uint8_t out[PUBKEY_PROOF_CHALLENGE_SIZE]) {
    if (out) memset(out, 0, PUBKEY_PROOF_CHALLENGE_SIZE);
    if (!w || player_idx < 0 || player_idx >= MAX_PLAYERS) return false;

    return server_issue_player_challenge(&w->players[player_idx], out);
}

bool server_issue_player_challenge(
    server_player_t *sp, uint8_t out[PUBKEY_PROOF_CHALLENGE_SIZE]) {
    if (out) memset(out, 0, PUBKEY_PROOF_CHALLENGE_SIZE);
    if (!sp || !sp->connected ||
        !sp->pubkey_set ||
        pubkey_is_zero(sp->pubkey) ||
        !sp->session_ready ||
        !secure_bytes_nonzero(sp->session_token,
                              sizeof(sp->session_token))) {
        return false;
    }
    /* Exactly one challenge belongs to a transport. Reissuing in place could
     * invalidate a proof already in flight or weaken replay accounting. */
    if (sp->pubkey_challenge_issued) return false;

    server_reset_pubkey_challenge(sp);
    sp->pubkey_proof_ok = false;
    if (!signal_crypto_random_bytes(sp->pubkey_challenge,
                                    sizeof(sp->pubkey_challenge)) ||
        !secure_bytes_nonzero(sp->pubkey_challenge,
                              sizeof(sp->pubkey_challenge))) {
        server_reset_pubkey_challenge(sp);
        return false;
    }
    sp->pubkey_challenge_issued = true;
    sp->grace_timer = SERVER_PUBKEY_PROOF_TIMEOUT_SECONDS;
    if (out) {
        memcpy(out, sp->pubkey_challenge,
               sizeof(sp->pubkey_challenge));
    }
    return true;
}

bool server_dispatch_pubkey_proof_message(
    world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_pubkey_proof_result_t *out) {
    server_player_t *sp = (w && player_idx >= 0 && player_idx < MAX_PLAYERS)
        ? &w->players[player_idx] : NULL;
    return server_verify_player_proof(sp, data, len, out);
}

bool server_verify_player_proof(
    server_player_t *sp, const uint8_t *data, int len,
    server_pubkey_proof_result_t *out) {
    if (out) {
        out->status = SERVER_PUBKEY_PROOF_MALFORMED;
        out->verified = false;
    }
    if (!sp || !data || len != PROVE_PUBKEY_MSG_SIZE ||
        data[0] != NET_MSG_PROVE_PUBKEY)
        return false;

    const uint8_t *pk = &data[PROVE_PUBKEY_PUBKEY_OFFSET];
    const uint8_t *token = &data[PROVE_PUBKEY_TOKEN_OFFSET];
    const uint8_t *sig = &data[PROVE_PUBKEY_SIG_OFFSET];
    server_pubkey_proof_status_t status = SERVER_PUBKEY_PROOF_OK;

    if (!sp->pubkey_set || !sp->session_ready) {
        status = SERVER_PUBKEY_PROOF_NO_REGISTRATION;
    } else if (!sp->pubkey_challenge_issued) {
        status = SERVER_PUBKEY_PROOF_NO_CHALLENGE;
    } else if (sp->pubkey_challenge_consumed) {
        status = SERVER_PUBKEY_PROOF_CHALLENGE_REPLAY;
    } else if (!secure_bytes_nonzero(
                   sp->pubkey_challenge,
                   sizeof(sp->pubkey_challenge))) {
        status = SERVER_PUBKEY_PROOF_NO_CHALLENGE;
    } else if (memcmp(pk, sp->pubkey, 32) != 0) {
        status = SERVER_PUBKEY_PROOF_PUBKEY_MISMATCH;
    } else if (memcmp(token, sp->session_token, 8) != 0) {
        status = SERVER_PUBKEY_PROOF_SESSION_MISMATCH;
    } else if (!pubkey_proof_verify(
                   pk, token, sp->pubkey_challenge, sig)) {
        /* Protocol v3 never accepts an unchallenged v1 proof. Classifying a
         * cryptographically valid legacy signature separately lets the wire
         * layer close a stale client immediately with an actionable reason,
         * while arbitrary bad signatures retain the bounded retry window. */
        status = pubkey_proof_v1_verify(pk, token, sig)
            ? SERVER_PUBKEY_PROOF_LEGACY_VERSION
            : SERVER_PUBKEY_PROOF_BAD_SIGNATURE;
    }

    if (status == SERVER_PUBKEY_PROOF_OK) {
        /*
         * Preserve a non-secret digest of the exact verified proof before
         * erasing its one-time challenge.  The recovery offer binds to this
         * transcript as well as the transport generation and identity.
         */
        static const char transcript_domain[] =
            "SIGNAL-pubkey-proof-transcript-v1";
        sha256_ctx_t transcript;
        sha256_init(&transcript);
        sha256_update(&transcript, transcript_domain,
                      sizeof(transcript_domain) - 1u);
        sha256_update(&transcript, sp->pubkey_challenge,
                      sizeof(sp->pubkey_challenge));
        sha256_update(&transcript, token, 8u);
        sha256_update(&transcript, pk, 32u);
        sha256_update(&transcript, sig, 64u);
        sha256_final(&transcript, sp->pubkey_proof_transcript);
        signal_memzero_explicit(&transcript, sizeof(transcript));
        sp->pubkey_proof_ok = true;
        sp->pubkey_challenge_consumed = true;
        memset(sp->pubkey_challenge, 0,
               sizeof(sp->pubkey_challenge));
    }
    if (out) {
        out->status = status;
        out->verified = status == SERVER_PUBKEY_PROOF_OK;
    }
    return true;
}

bool server_dispatch_legacy_save_claim_message(
    const world_t *w,
    int player_idx,
    const uint8_t *data,
    int len,
    server_legacy_save_claim_result_t *out) {
    if (out) out->status = SERVER_LEGACY_SAVE_CLAIM_MALFORMED;
    if (!w || !data || player_idx < 0 || player_idx >= MAX_PLAYERS ||
        len < 1 || data[0] != NET_MSG_CLAIM_LEGACY_SAVE) {
        return false;
    }

    /*
     * The retired format lets the claimant choose a filesystem basename.
     * Do not parse even one payload byte: valid signatures only prove
     * possession of the claimant's unrelated pubkey. Keeping this function
     * const and filesystem-free makes the containment boundary shared by the
     * dedicated and loopback authorities.
     */
    if (out) out->status = SERVER_LEGACY_SAVE_CLAIM_DISABLED;
    return false;
}

const char *server_pubkey_proof_status_name(
    server_pubkey_proof_status_t status) {
    switch (status) {
    case SERVER_PUBKEY_PROOF_OK: return "ok";
    case SERVER_PUBKEY_PROOF_MALFORMED: return "malformed";
    case SERVER_PUBKEY_PROOF_NO_REGISTRATION: return "no-registration";
    case SERVER_PUBKEY_PROOF_NO_CHALLENGE: return "no-challenge";
    case SERVER_PUBKEY_PROOF_CHALLENGE_REPLAY: return "challenge-replay";
    case SERVER_PUBKEY_PROOF_PUBKEY_MISMATCH: return "pubkey-mismatch";
    case SERVER_PUBKEY_PROOF_SESSION_MISMATCH: return "session-mismatch";
    case SERVER_PUBKEY_PROOF_LEGACY_VERSION: return "legacy-version";
    case SERVER_PUBKEY_PROOF_BAD_SIGNATURE: return "bad-signature";
    default: return "unknown";
    }
}

bool server_pubkey_proof_status_requires_disconnect(
    server_pubkey_proof_status_t status) {
    return status == SERVER_PUBKEY_PROOF_LEGACY_VERSION;
}

/* ================================================================== */
/* Layer A.3 of #479 — signed-action verification                     */
/* ================================================================== */

signed_action_result_t signed_action_verify(const world_t *w, int player_idx,
                                            const uint8_t *data, int len,
                                            uint8_t *out_action_type,
                                            uint64_t *out_nonce,
                                            const uint8_t **out_payload,
                                            uint16_t *out_payload_len) {
    if (!w || !data) return SIGNED_ACTION_REJECT_MALFORMED;
    if (player_idx < 0 || player_idx >= MAX_PLAYERS)
        return SIGNED_ACTION_REJECT_MALFORMED;
    /* Must include the type byte plus the 11-byte fixed header tail
     * (nonce + action_type + payload_len) plus a signature. */
    if (len < 1 + 11 + (int)SIGNED_ACTION_SIG_SIZE)
        return SIGNED_ACTION_REJECT_MALFORMED;
    if (data[0] != NET_MSG_SIGNED_ACTION)
        return SIGNED_ACTION_REJECT_MALFORMED;

    const server_player_t *sp = &w->players[player_idx];
    if (!server_player_can_use_pubkey_persistence(sp))
        return SIGNED_ACTION_REJECT_NO_PUBKEY;

    /* Layout: [type:1][nonce:8][action_type:1][payload_len:2][payload][sig:64] */
    uint64_t nonce       = wire_read_u64_le(&data[1]);
    uint8_t  action_type = data[9];
    uint16_t payload_len = wire_read_u16_le(&data[10]);
    if (payload_len > SIGNED_ACTION_MAX_PAYLOAD)
        return SIGNED_ACTION_REJECT_MALFORMED;
    int expected = 1 + 11 + (int)payload_len + (int)SIGNED_ACTION_SIG_SIZE;
    if (len != expected)
        return SIGNED_ACTION_REJECT_MALFORMED;
    if (action_type == 0 || action_type >= SIGNED_ACTION_COUNT)
        return SIGNED_ACTION_REJECT_UNKNOWN_TYPE;

    /* Reconstruct the signed message: nonce(8) || action_type(1) ||
     * payload_len(2) || payload. The signature covers exactly these
     * bytes; the leading message-type byte and trailing signature are
     * NOT signed. */
    const uint8_t *payload = &data[12];
    const uint8_t *sig     = &data[12 + payload_len];

    /* The signed prefix is contiguous in `data` (bytes [1..12+payload_len)),
     * so we don't need to memcpy into a scratch buffer. */
    if (!signal_crypto_verify(sig, &data[1], (size_t)(11 + payload_len),
                              sp->pubkey)) {
        return SIGNED_ACTION_REJECT_BAD_SIG;
    }

    /* Replay protection: nonce must be strictly greater than the
     * persisted high-water mark. last_signed_nonce==0 means "no
     * action accepted yet" — any non-zero nonce is fine. */
    if (nonce == 0 || nonce <= sp->last_signed_nonce)
        return SIGNED_ACTION_REJECT_REPLAY;

    if (out_action_type) *out_action_type = action_type;
    if (out_nonce)       *out_nonce       = nonce;
    if (out_payload)     *out_payload     = payload;
    if (out_payload_len) *out_payload_len = payload_len;
    return SIGNED_ACTION_OK;
}

/* ================================================================== */
/* Public: player_init_ship                                           */
/* ================================================================== */

bool server_player_has_live_session(const server_player_t *sp) {
    if (!sp || !sp->connected || !sp->session_ready ||
        !secure_bytes_nonzero(
            sp->session_token, sizeof(sp->session_token))) {
        return false;
    }
    /* Anonymous/token-only sessions remain a supported compatibility path.
     * Once a pubkey is asserted, issuing a challenge is not authentication:
     * the proof must succeed and consume that one-time challenge first. */
    return !sp->pubkey_set ||
           (sp->pubkey_proof_ok && sp->pubkey_challenge_consumed);
}

bool server_player_tick_auth_timeout(server_player_t *sp,
                                     float elapsed_seconds) {
    if (!sp || !sp->connected || sp->grace_period ||
        elapsed_seconds <= 0.0f) {
        return false;
    }
    bool awaiting_session = !sp->session_ready;
    bool awaiting_proof =
        sp->session_ready &&
        sp->pubkey_set &&
        sp->pubkey_challenge_issued &&
        (!sp->pubkey_proof_ok || !sp->pubkey_challenge_consumed);
    if (!awaiting_session && !awaiting_proof) return false;
    sp->grace_timer -= elapsed_seconds;
    return sp->grace_timer <= 0.0f;
}

bool server_player_is_gameplay_ready(const server_player_t *sp) {
    if (!sp || !sp->connected || sp->grace_period || !sp->ship)
        return false;
    /* Local/test harness players and headless bots have no socket and retain
     * the historical connected simulation semantics once a ship component
     * exists. Real transports must additionally complete either token-only
     * SESSION or challenge-gated pubkey auth. */
    if (!sp->connection || sp->connection->conn == NULL) return true;
    return server_player_has_live_session(sp);
}

void world_player_runtime_slot_reset(world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS) return;
    memset(&w->connections[player_slot], 0,
           sizeof(w->connections[player_slot]));
    memset(&w->replications[player_slot], 0,
           sizeof(w->replications[player_slot]));
    memset(&w->players[player_slot], 0, sizeof(w->players[player_slot]));
    w->players[player_slot].connection = &w->connections[player_slot];
    w->players[player_slot].replication = &w->replications[player_slot];
}

bool world_player_abort_provisional_legacy_recovery(
    world_t *w, int player_slot) {
    if (!w || player_slot < 0 || player_slot >= MAX_PLAYERS)
        return false;
    server_player_t *sp = &w->players[player_slot];
    if (!sp->legacy_recovery_save_pending ||
        sp->pubkey_identity_finalized ||
        sp->ship != NULL ||
        !entity_ref_is_none(sp->ship_ref) ||
        sp->ship_asset_id != SHIP_ASSET_ID_NONE ||
        w->characters[player_slot].active) {
        return false;
    }
    world_player_runtime_slot_reset(w, player_slot);
    return true;
}

void server_player_clear_live_session_identity(server_player_t *sp) {
    if (!sp) return;
    memset(sp->session_token, 0, sizeof(sp->session_token));
    sp->session_ready = false;
    memset(sp->pubkey, 0, sizeof(sp->pubkey));
    sp->pubkey_set = false;
    sp->pubkey_proof_ok = false;
    sp->pubkey_identity_finalized = false;
    server_reset_pubkey_challenge(sp);
    sp->legacy_recovery_save_pending = false;
    sp->preserve_live_state_on_pubkey_finalize = false;
    sp->last_signed_nonce = 0;
}

bool server_player_abandon_pending_pubkey_identity(server_player_t *sp) {
    if (!sp || !sp->pubkey_set || sp->pubkey_identity_finalized)
        return false;
    memset(sp->pubkey, 0, sizeof(sp->pubkey));
    sp->pubkey_set = false;
    sp->pubkey_proof_ok = false;
    server_reset_pubkey_challenge(sp);
    sp->preserve_live_state_on_pubkey_finalize = false;
    return true;
}

void server_player_reset_input_stream(server_player_t *sp) {
    if (!sp) return;
    memset(sp->movement_queue, 0, sizeof(sp->movement_queue));
    sp->movement_queue_count = 0;
    sp->last_input_seq = 0;
    sp->last_input_tick = 0;
    sp->last_input_client_sent_ms = 0;
    sp->last_input_server_recv_ms = 0;
    sp->last_input_action_id = 0;
    sp->last_input_action_id_valid = false;
    server_player_reset_authoritative_ack_state(sp);
}

void server_player_clear_transient_input(server_player_t *sp) {
    if (!sp) return;
    memset(sp->sold_pod_generation, 0, sizeof(sp->sold_pod_generation));
    sp->input = (input_intent_t){
        .service_sell_only = COMMODITY_COUNT,
        .service_sell_grade = MINING_GRADE_COUNT,
        .place_target_station = -1,
        .place_target_ring = -1,
        .place_target_slot = -1,
        .plan_station = -1,
        .plan_ring = -1,
        .plan_slot = -1,
        .cancel_planned_station = -1,
        .cancel_plan_st = -1,
        .cancel_plan_ring = -1,
        .cancel_plan_sl = -1,
        .buy_grade = MINING_GRADE_COUNT,
        .mining_target_hint = -1,
    };
    server_player_reset_input_stream(sp);
    sp->boost_hold_timer = 0.0f;
    sp->actual_thrusting = false;
    sp->docking_approach = false;
    sp->beam_active = false;
    sp->beam_hit = false;
    sp->beam_ineffective = false;
    sp->scan_active = false;
    sp->scan_target_type = 0;
    sp->scan_target_index = -1;
    sp->scan_module_index = -1;
    if (sp->ship) sp->ship->tractor_active = false;
}

void player_init_ship(server_player_t *sp, world_t *w) {
    if (!sp) return;
    int player_slot = player_slot_for_ptr(w, sp);
    if (player_slot >= 0 && !world_player_ship_slot_activate(w, player_slot))
        return;
    if (!sp->ship) return;
    if (player_slot >= 0 && !world_character_bind_player(w, player_slot))
        return;
    uint32_t prior_asset_id = sp->ship_asset_id;
    if (player_slot >= 0) player_detach_all_tow_targets(w, sp);
    ship_cleanup(sp->ship);
    memset(sp->ship, 0, sizeof(*sp->ship));
    (void)ship_manifest_bootstrap(sp->ship);
    server_player_clear_transient_input(sp);
    sp->ship_asset_id = prior_asset_id;
    sp->docked          = true;
    sp->current_station = 0;
    sp->dock_berth      = -1;
    /* Seed credits are granted by player_seed_credits() AFTER session_token is set.
     * Calling ledger_earn here would use the wrong (zero) token on the server. */
    sp->nearby_station  = 0;
    sp->in_dock_range   = true;
    sp->hover_asteroid  = -1;
    /* Default to "deliver everything matching" — selective delivery
     * is opt-in via NET_ACTION_DELIVER_COMMODITY. */
    sp->input.service_sell_only = COMMODITY_COUNT;
    sp->input.service_sell_grade = MINING_GRADE_COUNT;
    sp->input.service_sell_one = false;
    sp->autopilot_mode = 0;
    sp->autopilot_state = 0;
    sp->autopilot_target = -1;
    sp->autopilot_station_target = -1;
    sp->autopilot_cargo = COMMODITY_COUNT;
    sp->autopilot_timer = 0.0f;

    if (player_slot >= 0 && ship_asset_claim_for_player(w, player_slot, 0)) {
        return;
    }

    if (player_slot >= 0) {
        sp->ship->hull_class = HULL_CLASS_MINER;
        sp->ship->hull = 0.0f;
        sp->ship->angle = PI_F * 0.5f;
        sp->ship->comm_range = 1500.0f;
        memset(sp->ship->towed_fragments, -1, sizeof(sp->ship->towed_fragments));
        memset(sp->ship->towed_pods, -1, sizeof(sp->ship->towed_pods));
        sp->ship->towed_scaffold = -1;
        anchor_ship_in_station(sp, w);
        return;
    }

    sp->ship->hull_class = HULL_CLASS_MINER;
    sp->ship->hull       = hull_max_for_class(HULL_CLASS_MINER);
    sp->ship->angle      = PI_F * 0.5f;
    memset(sp->ship->towed_fragments, -1, sizeof(sp->ship->towed_fragments));
    memset(sp->ship->towed_pods, -1, sizeof(sp->ship->towed_pods));
    sp->ship->towed_scaffold = -1;
    sp->ship->tractor_active = false;  /* driven by tractor_hold each frame */
    sp->ship->comm_range     = 1500.0f; /* H-ping reach — roughly one screen */
    anchor_ship_in_station(sp, w);
    /* Stack-only harness players are not backed by world player slots,
     * so they keep the old direct bootstrap. Real players must bind a
     * durable ship_asset_t above. */
    if (w && sp->docked && sp->current_station >= 0 &&
        sp->current_station < MAX_STATIONS) {
        gossip_dock_handshake(w, sp->current_station,
                              &sp->ship->knowledge);
    }
}

/* Charge the spawn / docking fee at the player's current station.
 * Replaces the legacy "+50 starter grant" — ships now begin in the
 * red and have to earn their way out. Fee scales with station ring
 * count: 50 cr at a 1-ring outpost, 100 at a 2-ring station, 300 at
 * a full 3-ring hub. Skips if a ledger entry already exists for this
 * token (e.g. save reload, reconnect, post-death respawn) so a
 * player isn't charged twice for the same berth. */
void player_seed_credits(server_player_t *sp, world_t *w) {
    int st = sp->current_station;
    if (st < 0 || st >= MAX_STATIONS) st = 0;
    /* Already established a ledger here? Skip — debt and earnings
     * carry across reconnects and respawns.
     *
     * Identity-aware lookup: verified-pubkey players match the
     * full 32-byte pubkey entry (the same one their earnings credit
     * to). Legacy session-token players match the SHA256-of-token
     * pseudokey via the existing ledger_balance shim. The OLD code
     * here did `memcmp(ledger.player_pubkey, session_token, 8)` —
     * comparing the first 8 bytes of a 32-byte sha256 against the
     * raw session token, which never matches even for legacy
     * players, so the fee was charged on every reconnect. */
    if (server_player_can_use_pubkey_persistence(sp)) {
        for (int i = 0; i < w->stations[st].ledger_count; i++) {
            if (memcmp(w->stations[st].ledger[i].player_pubkey,
                       sp->pubkey, 32) == 0) {
                return;
            }
        }
        int fee = station_spawn_fee(&w->stations[st]);
        ledger_force_debit_by_pubkey(&w->stations[st], sp->pubkey,
                                     (float)fee, sp->ship);
        return;
    }
    /* Legacy: derive the pseudokey via the same helper ledger_balance
     * uses, then compare full 32 bytes. token_to_pseudo_pubkey copies
     * 8 bytes of token + 24 zero bytes — NOT a sha256. */
    uint8_t pseudo[32];
    token_to_pseudo_pubkey(sp->session_token, pseudo);
    for (int i = 0; i < w->stations[st].ledger_count; i++) {
        if (memcmp(w->stations[st].ledger[i].player_pubkey,
                   pseudo, 32) == 0) {
            return;
        }
    }
    int fee = station_spawn_fee(&w->stations[st]);
    ledger_force_debit(&w->stations[st], sp->session_token, (float)fee, sp->ship);
}
