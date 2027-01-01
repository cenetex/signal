#include "story_runtime.h"

#include "client.h"
#include "story_loop.h"
#include "progress_store.h"

#include "input.h"
#include "onboarding.h"
#include "broken_corridor.h"
#include "manifest.h"
#include "module_schema.h"

static void story_runtime_save(void)
{
    client_progress_save_story(g.worker_story.flags);
}

void story_runtime_load(void)
{
    if (g.worker_story.loaded) return;
    g.worker_story = (worker_story_state_t){
        .loaded = true, .flags = client_progress_current().story,
    };
}

static bool story_runtime_finish_mark(bool changed,
                                      worker_story_beat_t before,
                                      char *notice,
                                      size_t notice_size)
{
    if (notice && notice_size > 0) notice[0] = '\0';
    if (!changed) return false;
    story_runtime_save();
    if (worker_story_beat(&g.worker_story) == before) return false;
    const char *line = worker_story_transition_line(before);
    if (!line[0]) return false;
    if (notice && notice_size > 0)
        snprintf(notice, notice_size, "%s", line);
    return true;
}

bool story_runtime_mark_hail(int station_index,
                             char *notice, size_t notice_size)
{
    worker_story_beat_t before = worker_story_beat(&g.worker_story);
    bool changed = worker_story_mark_hail(&g.worker_story, station_index);
    return story_runtime_finish_mark(changed, before, notice, notice_size);
}

bool story_runtime_mark_delivery(char *notice, size_t notice_size)
{
    worker_story_beat_t before = worker_story_beat(&g.worker_story);
    bool changed = worker_story_mark_delivery(&g.worker_story);
    return story_runtime_finish_mark(changed, before, notice, notice_size);
}

bool story_runtime_mark_dock(int station_index,
                             char *notice, size_t notice_size)
{
    worker_story_beat_t before = worker_story_beat(&g.worker_story);
    bool changed = worker_story_mark_dock(&g.worker_story, station_index);
    return story_runtime_finish_mark(changed, before, notice, notice_size);
}

void story_runtime_bulletin(const sim_event_t *ev)
{
    if (ev->operator_post.station != CORRIDOR_WORKS) return;
    worker_story_state_t *story = &g.worker_story;
    worker_story_beat_t before = worker_story_beat(story);
    int npc = ev->operator_post.npc;
    int frames = ev->operator_post.frames;
    if (ev->operator_post.phase == CORRIDOR_REPORT) {
        if (ev->player_id != g.local_player_slot) return;
        uint16_t saved_flags = story->flags;
        story->frame_stock = (uint8_t)frames;
        story->flights = ev->operator_post.flights;
        story->remembered = ev->operator_post.remembered;
        story->rescue_contract_tag = ev->operator_post.rescue_contract_tag;
        /* Only an open call or our own claim gets a fresh waypoint. */
        story->beacon = false;
        story->site_tag = ev->operator_post.site_tag;
        story->scaffold_placed = ev->operator_post.scaffold_placed;
        story->frames_needed = ev->operator_post.frames_needed;
        story->frames_supplied = ev->operator_post.frames_supplied;
        uint8_t tag = npc < MAX_NPC_SHIPS ? (uint8_t)(npc + 1) : 0;
        if (tag != story->tug_tag) story->watched_crossing = false;
        story->tug_tag = tag;
        if (!worker_story_survey(story, ev->operator_post.in_lane, ev->operator_post.site)) return;
        if (story->flags != saved_flags) story_runtime_save();
        worker_story_beat_t after = worker_story_beat(story);
        if (after < before)
            set_notice("KEPLER // No working relay at the gap. Check the plan.");
        else
            set_notice("%s", worker_story_transition_line(after == WORKER_STORY_ROAD_BACK
                                                          ? WORKER_STORY_REWARD : before));
        return;
    }
    if (ev->operator_post.phase == CORRIDOR_POD_PAID) {
        char notice[192];
        if (ev->player_id == g.local_player_slot &&
            story_runtime_mark_delivery(notice, sizeof(notice)))
            set_notice("%s", notice);
        return;
    }
    if (npc >= MAX_NPC_SHIPS) return;
    if (ev->operator_post.phase == CORRIDOR_BEACON) {
        vec2 pos = ev->operator_post.blocker;
        if (ev->player_id != g.local_player_slot || story->tug_tag != npc + 1 ||
            !story->rescue_contract_tag ||
            story->rescue_contract_tag != ev->operator_post.rescue_contract_tag ||
            !isfinite(pos.x) || !isfinite(pos.y)) return;
        story->blocker_x = pos.x;
        story->blocker_y = pos.y;
        story->laser_level = ev->operator_post.laser_level;
        story->beacon = true;
        return;
    }
    if (ev->operator_post.phase == CORRIDOR_RESCUED) {
        if (ev->player_id != g.local_player_slot) return;
        story->beacon = false;
        story->rescue_contract_tag = 0;
        story->remembered = true;
        set_notice("%s", ev->operator_post.remembered
            ? "GULL-7 // Knew that beam was yours. Thanks again."
            : "GULL-7 // That was close. I owe you one, pilot.");
        return;
    }
    if (frames <= 0) return;
    switch (ev->operator_post.phase) {
    case CORRIDOR_DISTRESS: {
        story->tug_tag = (uint8_t)(npc + 1);
        story->rescue_contract_tag = ev->operator_post.rescue_contract_tag;
        char call[128];
        snprintf(call, sizeof(call), "GULL-7 // Rock across my bow. %s",
                 g.onboarding.story_focus ? "Clear my lane, pilot." : "[G] Story for bearing.");
        onboarding_format_controls(call, sizeof(call));
        set_notice("%s", call);
        break;
    }
    case CORRIDOR_DEPARTED:
        story->beacon = false;
        story->rescue_contract_tag = 0;
        story->tug_tag = (uint8_t)(npc + 1);
        story->watched_crossing = false;
        set_notice("GULL-7 // Leaving Kepler with %d frame%s for Helios.", frames,
                   frames == 1 ? "" : "s");
        break;
    case CORRIDOR_CROSSED:
        story->tug_tag = (uint8_t)(npc + 1);
        story->watched_crossing = story->survey_received && before == WORKER_STORY_ROAD_BACK;
        set_notice("GULL-7 // Passing Blackglass. I can hear Helios from here.");
        break;
    case CORRIDOR_ARRIVED: {
        char notice[192];
        if (story->watched_crossing && story->tug_tag == npc + 1 &&
            story_runtime_mark_delivery(notice, sizeof(notice)))
            set_notice("%s", notice);
        else
            set_notice("HELIOS // GULL-7 delivered %d frame%s to the yard.", frames,
                       frames == 1 ? "" : "s");
        story->tug_tag = 0;
        story->beacon = false;
        story->rescue_contract_tag = 0;
        story->watched_crossing = false;
        break;
    }
    default: break;
    }
}

/* Stop pointing as soon as the current position works. Other pilots may
 * have built at the preferred site, so try the shoulders of the gap too. */
static bool story_relay_target(vec2 *target)
{
    const station_t *stations = g.world.stations;
    vec2 fix;
    if (!corridor_fix(stations, &fix)) return false;
    vec2 here = LOCAL_PLAYER.ship->pos;
    if (corridor_site(stations, here, OUTPOST_SIGNAL_RANGE) &&
        outpost_plan_slot(&g.world, here) >= 0) {
        *target = here;
        return true;
    }
    vec2 toward_yard = v2_norm(v2_sub(stations[CORRIDOR_YARD].pos, fix));
    vec2 across = v2(-toward_yard.y, toward_yard.x);
    static const int offsets[][2] = {
        {1700, 0}, {1700, 1800}, {1700, -1800}, {0, 2200},
        {-1700, 0}, {-1700, 1800}, {-1700, -1800}
    };
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        vec2 site = v2_add(fix, v2_add(v2_scale(toward_yard, (float)offsets[i][0]),
                                      v2_scale(across, (float)offsets[i][1])));
        if (!corridor_site(stations, site, OUTPOST_SIGNAL_RANGE) ||
            outpost_plan_slot(&g.world, site) < 0) continue;
        *target = site;
        return true;
    }
    return false;
}

/* Only a server-confirmed founder report may pick a relay. The station
 * snapshot and private report can arrive in either order on reconnect. */
static const station_t *construction_site(void)
{
    const worker_story_state_t *story = &g.worker_story;
    int slot = (int)story->site_tag - 1;
    if (!story->survey_received || story->live_site != CORRIDOR_PLANNED ||
        slot < SIGNAL_FIRST_OUTPOST_INDEX || slot >= MAX_STATIONS) return NULL;
    const station_t *site = &g.world.stations[slot];
    if (!(story->scaffold_placed ? site->scaffold : site->planned) ||
        !corridor_site(g.world.stations, site->pos, OUTPOST_SIGNAL_RANGE)) return NULL;
    return site;
}

/* A towed crate is not in the hold yet. Only its issuing station can
 * unpack it. Never direct a contract shipment to the unpack action. */
static int frame_unpack_station(const ship_t *ship)
{
    for (int t = 0; t < ship_towed_pod_count(ship); t++) {
        int index = ship->towed_pods[t];
        if (index < 0 || index >= MAX_CARGO_PODS) continue;
        const cargo_pod_t *pod = &g.world.cargo_pods[index];
        if (!pod->active || pod->kind != CARGO_POD_CARGO || pod->shipment_id ||
            pod->commodity != COMMODITY_FRAME || !pod->quantity) continue;
        int origin = (int)pod->summary_origin_station - 1;
        if (pod->manifest_count != pod->quantity || pod->manifest_count > CARGO_POD_MANIFEST_CAP)
            continue;
        /* Remote snapshots carry summaries in place of manifest units. */
        if (pod->manifest_units[0].commodity == COMMODITY_FRAME) {
            origin = pod->manifest_units[0].origin_station;
            for (int i = 1; i < pod->manifest_count; i++)
                if (pod->manifest_units[i].commodity != COMMODITY_FRAME ||
                    pod->manifest_units[i].origin_station != origin) { origin = -1; break; }
        } else if (!(pod->summary_flags & CARGO_POD_SUMMARY_EXACT_MATERIAL)) continue;
        if (origin >= 0 && origin < MAX_STATIONS &&
            (!pod->custody_station || pod->custody_station == origin + 1) &&
            station_provides_docking(&g.world.stations[origin])) return origin;
    }
    return -1;
}

/* The dock panel, flight subtitle and compass resolve this same action.
 * Pass NULL for the message to request only a world-space destination. */
static bool construction_target(vec2 *target, char *message, size_t size)
{
    const station_t *site = construction_site();
    const worker_story_state_t *story = &g.worker_story;
    const ship_t *ship = LOCAL_PLAYER.ship;
    const station_t *stations = g.world.stations;
    if (!site) {
        if (message) snprintf(message, size, "Waiting for Kepler to confirm your relay site.");
        return false;
    }

    if (story->scaffold_placed) {
        int held = ship_finished_count(ship, COMMODITY_FRAME);
        int left = story->frames_needed - story->frames_supplied;
        if (left <= 0) {
            if (message) snprintf(message, size, "All frames delivered. Awaiting relay activation.");
            return false;
        }
        int destination = (int)story->site_tag - 1;
        const char *action;
        if (held > 0) {
            if (LOCAL_PLAYER.docked && LOCAL_PLAYER.current_station == destination)
                action = g.station_view == STATION_VIEW_TRADE ? "Supply [S] at" : "Open TRADE [TAB] at";
            else
                action = LOCAL_PLAYER.docked ? "Launch [E] for" : "Dock [E] at";
        } else if ((destination = frame_unpack_station(ship)) >= 0) {
            action = "Unpack in TRADE at";
        } else {
            float best = 1e30f;
            for (int i = 0; i < MAX_STATIONS; i++) {
                const station_t *st = &stations[i];
                if (!station_is_active(st) || !station_provides_docking(st) ||
                    !station_has_module(st, MODULE_FRAME_PRESS)) continue;
                float d = v2_dist_sq(ship->pos, st->pos);
                if (d < best) { best = d; destination = i; }
            }
            if (destination < 0) {
                if (message) snprintf(message, size, "No active frame press. %u/%u frames. %d to collect.",
                                      (unsigned)story->frames_supplied, (unsigned)story->frames_needed, left);
                return false;
            }
            action = "Take ferrite ingots to the frame press at";
        }
        *target = stations[destination].pos;
        if (message) {
            int missing = left > held ? left - held : 0;
            snprintf(message, size, "%s %s. %u/%u frames. %d aboard. %d to collect.",
                     action, station_short_name(destination), (unsigned)story->frames_supplied,
                     (unsigned)story->frames_needed, held, missing);
        }
        return true;
    }

    int tow = ship->towed_scaffold;
    if (tow >= 0 && tow < MAX_SCAFFOLDS && g.world.scaffolds[tow].active &&
        g.world.scaffolds[tow].module_type == MODULE_SIGNAL_RELAY) {
        *target = site->pos;
        if (message) snprintf(message, size, "Tow relay to %s. Place [E] at the blueprint.",
                              station_short_name((int)story->site_tag - 1));
        return true;
    }
    int loose = -1;
    float best = 1e30f;
    for (int i = 0; i < MAX_SCAFFOLDS; i++) {
        const scaffold_t *sc = &g.world.scaffolds[i];
        if (!sc->active || sc->owner != g.local_player_slot ||
            sc->module_type != MODULE_SIGNAL_RELAY || sc->state != SCAFFOLD_LOOSE) continue;
        float d = v2_dist_sq(sc->pos, ship->pos);
        if (d < best) { best = d; loose = i; }
    }
    if (loose >= 0) {
        *target = g.world.scaffolds[loose].pos;
        if (message) snprintf(message, size, "%sHOLD [SPACE] near your loose relay.",
                              LOCAL_PLAYER.docked ? "Launch [E]. " : "");
        return true;
    }

    /* Prefer a yard with a frame press so the pilot need not import
     * every frame. An existing order always wins over a new purchase. */
    int yard = -1;
    for (int i = 0; i < MAX_STATIONS; i++) {
        const station_t *st = &stations[i];
        if (!station_is_active(st) || !station_provides_docking(st)) continue;
        for (int j = 0; j < st->pending_scaffold_count && j < 4; j++) {
            if (st->pending_scaffolds[j].owner != g.local_player_slot ||
                st->pending_scaffolds[j].type != MODULE_SIGNAL_RELAY) continue;
            *target = st->pos;
            if (message) {
                int n = station_nascent_scaffold_index(g.world.scaffolds, MAX_SCAFFOLDS, i);
                if (j == 0 && n >= 0)
                    snprintf(message, size, "%s relay kit %d/%d frames. Feed the yard frame hopper.",
                             station_short_name(i), (int)g.world.scaffolds[n].build_amount,
                             (int)module_build_cost_lookup(MODULE_SIGNAL_RELAY));
                else
                    snprintf(message, size, "%s relay queued. Tow frames to its frame hopper.",
                             station_short_name(i));
            }
            return true;
        }
        if (st->pending_scaffold_count >= 4 || !station_can_order_scaffold(st, MODULE_SIGNAL_RELAY))
            continue;
        float d = v2_dist_sq(st->pos, ship->pos);
        bool press = station_has_module(st, MODULE_FRAME_PRESS);
        bool current_press = yard >= 0 && station_has_module(&stations[yard], MODULE_FRAME_PRESS);
        if (yard < 0 || (press != current_press ? press : d < best)) { yard = i; best = d; }
    }
    if (yard < 0) {
        if (message) snprintf(message, size, "No relay yard available. Check the shipyard queues.");
        return false;
    }
    *target = stations[yard].pos;
    if (message) {
        if (LOCAL_PLAYER.docked && LOCAL_PLAYER.current_station == yard)
            snprintf(message, size, "Order a Signal Relay in YARD. Fee %d local credits.",
                     scaffold_order_fee(MODULE_SIGNAL_RELAY));
        else
            snprintf(message, size, "Order a Signal Relay at %s. Open YARD after docking.",
                     station_short_name(yard));
    }
    return true;
}

bool story_runtime_target(vec2 *target)
{
    if (!target || !LOCAL_PLAYER.ship) return false;
    if (g.onboarding.story_focus && g.worker_story.beacon) {
        *target = v2(g.worker_story.blocker_x, g.worker_story.blocker_y);
        return true;
    }
    const station_t *stations = g.world.stations;
    int station;
    switch (worker_story_beat(&g.worker_story)) {
    case WORKER_STORY_CALL:      station = CORRIDOR_WORKS; break;
    case WORKER_STORY_MENTOR:    station = CORRIDOR_YARD; break;
    case WORKER_STORY_THRESHOLD: return corridor_fix(stations, target);
    case WORKER_STORY_ORDEAL:    station = SIGNAL_FREEPORT_STATION_INDEX; break;
    case WORKER_STORY_APPROACH:  return story_relay_target(target);
    case WORKER_STORY_REWARD:    return construction_target(target, NULL, 0);
    case WORKER_STORY_RETURN:    station = 0; break;
    default: return false;
    }
    if (!station_exists(&stations[station])) return false;
    *target = stations[station].pos;
    return true;
}

static void story_bearing(vec2 target, char *out, size_t cap)
{
    vec2 delta = v2_sub(target, LOCAL_PLAYER.ship->pos);
    vec2 forward = v2_from_angle(LOCAL_PLAYER.ship->angle);
    float angle = atan2f(v2_cross(forward, delta), v2_dot(forward, delta));
    int distance = (int)lroundf(v2_len(delta));
    if (fabsf(angle) < 0.12f)
        snprintf(out, cap, "%d u ahead", distance);
    else
        snprintf(out, cap, "%d u, %d deg %s", distance,
                 (int)lroundf(fabsf(angle) * 180.0f / PI_F), angle > 0 ? "left" : "right");
}

bool story_runtime_hint(char *label, size_t label_size,
                        char *message, size_t message_size)
{
    worker_story_state_t *story = &g.worker_story;
    if (g.onboarding.story_focus && story->beacon && LOCAL_PLAYER.ship) {
        char bearing[64];
        story_bearing(v2(story->blocker_x, story->blocker_y), bearing, sizeof(bearing));
        snprintf(label, label_size, "STORY // FIRST RESCUE");
        if (LOCAL_PLAYER.ship->mining_level < story->laser_level)
            snprintf(message, message_size, "GULL-7 blocked. Rock %s requires L%u laser.",
                     bearing, (unsigned)story->laser_level + 1);
        else if (LOCAL_PLAYER.docked)
            snprintf(message, message_size, "GULL-7 blocked. Launch [E] to reach the rock %s.", bearing);
        else
            snprintf(message, message_size, "GULL-7 blocked. Fracture the marked rock %s. Hold [M].", bearing);
        return true;
    }
    if (!worker_story_directive(story, label, label_size, message, message_size)) return false;
    if (!LOCAL_PLAYER.ship) return true;
    worker_story_beat_t beat = worker_story_beat(story);
    if (beat == WORKER_STORY_REWARD) {
        vec2 destination;
        snprintf(label, label_size, "STORY // RELAY");
        construction_target(&destination, message, message_size);
        return true;
    }
    if (beat == WORKER_STORY_ROAD_BACK) {
        if (story->watched_crossing)
            snprintf(message, message_size, "GULL-7 cleared Blackglass. Wait for the Helios receipt.");
        else if (story->rescue_contract_tag)
            snprintf(message, message_size, "GULL-7 blocked. Another pilot has the call.");
        else if (story->tug_tag)
            snprintf(message, message_size, "GULL-7 inbound. Listen for the Blackglass crossing.");
        else if (story->survey_received)
            snprintf(message, message_size, "Helios stock %u. Tow Kepler frames through the gap to the Helios hopper.",
                     (unsigned)story->frame_stock);
        return true;
    }
    vec2 target;
    if (!story_runtime_target(&target)) {
        if (beat == WORKER_STORY_APPROACH)
            snprintf(message, message_size, "Find open fringe near the gap. Check coverage with [B].");
        return true;
    }
    char bearing[64];
    story_bearing(target, bearing, sizeof(bearing));
    switch (beat) {
    case WORKER_STORY_CALL:
        snprintf(message, message_size, "KRX-472 missed a corridor check-in. Hail [H] Helios, %s.", bearing);
        break;
    case WORKER_STORY_MENTOR:
        if (story->survey_received)
            snprintf(message, message_size, "Helios stock %u. Hail [H] Kepler Yard, %s.",
                     (unsigned)story->frame_stock, bearing);
        break;
    case WORKER_STORY_THRESHOLD:
        snprintf(message, message_size, "Cross the Kepler-Helios gap. Weak point %s.", bearing);
        break;
    case WORKER_STORY_ORDEAL:
        snprintf(message, message_size, "Blackglass %s. Hail [H] within docking range.", bearing);
        break;
    case WORKER_STORY_APPROACH:
        if (v2_dist_sq(target, LOCAL_PLAYER.ship->pos) == 0.0f)
            snprintf(message, message_size, "This site covers the gap. Plan a relay [B], then [E] to lock.");
        else
            snprintf(message, message_size, "Relay site %s. Plan [B].", bearing);
        break;
    case WORKER_STORY_RETURN:
        snprintf(message, message_size, "Prospect %s. Dock [E] to report the crossing.", bearing);
        break;
    default: break;
    }
    return true;
}

bool story_runtime_is_complete(void)
{
    return worker_story_is_complete(&g.worker_story);
}
