#include "story_runtime.h"

#include "client.h"
#include "story_loop.h"
#include "progress_store.h"

#include "input.h"
#include "broken_corridor.h"

static void story_runtime_save(void)
{
    client_progress_save_story(g.worker_story.flags);
}

void story_runtime_load(void)
{
    if (g.worker_story.loaded) return;
    g.worker_story.loaded = true;
    g.worker_story.flags = client_progress_current().story;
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
    if (npc >= MAX_NPC_SHIPS || frames <= 0) return;
    switch (ev->operator_post.phase) {
    case CORRIDOR_DEPARTED:
        story->tug_tag = (uint8_t)(npc + 1);
        story->watched_crossing = false;
        set_notice("GULL-7 // Leaving Kepler with %d frames for Helios.", frames);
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
            set_notice("HELIOS // GULL-7 delivered %d frames to the yard.", frames);
        story->tug_tag = 0;
        story->watched_crossing = false;
        break;
    }
    default: break;
    }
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
    if (!worker_story_directive(story, label, label_size, message, message_size)) return false;
    if (!LOCAL_PLAYER.ship) return true;
    const station_t *stations = g.world.stations;
    char bearing[64];
    vec2 fix;
    switch (worker_story_beat(story)) {
    case WORKER_STORY_MENTOR:
        if (story->survey_received) {
            story_bearing(stations[CORRIDOR_YARD].pos, bearing, sizeof(bearing));
            snprintf(message, message_size, "Helios has %u frames. Hail [H] Kepler Yard, %s.",
                     (unsigned)story->frame_stock, bearing);
        }
        break;
    case WORKER_STORY_THRESHOLD:
        if (corridor_fix(stations, &fix)) {
            story_bearing(fix, bearing, sizeof(bearing));
            snprintf(message, message_size, "Cross the Kepler-Helios gap. Weak point %s.", bearing);
        }
        break;
    case WORKER_STORY_ORDEAL:
        story_bearing(stations[SIGNAL_FREEPORT_STATION_INDEX].pos, bearing, sizeof(bearing));
        snprintf(message, message_size, "Blackglass %s. Hail [H] within docking range.", bearing);
        break;
    case WORKER_STORY_APPROACH:
        if (corridor_site(stations, LOCAL_PLAYER.ship->pos, OUTPOST_SIGNAL_RANGE) &&
            outpost_plan_slot(&g.world, LOCAL_PLAYER.ship->pos) >= 0)
            snprintf(message, message_size, "This site covers the gap. Plan a relay [B], then [E] to lock.");
        else if (corridor_fix(stations, &fix)) {
            /* Aim short of the fix so the freeport exclusion zone is clear. */
            vec2 toward_yard = v2_norm(v2_sub(stations[CORRIDOR_YARD].pos, fix));
            vec2 across = v2(-toward_yard.y, toward_yard.x);
            static const int offsets[][2] = {
                {1700, 0}, {1700, 1800}, {1700, -1800}, {0, 2200},
                {-1700, 0}, {-1700, 1800}, {-1700, -1800}
            };
            snprintf(message, message_size, "Find open fringe within 3000 u of the gap. Check coverage with [B].");
            for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
                vec2 site = v2_add(fix, v2_add(v2_scale(toward_yard, (float)offsets[i][0]),
                                              v2_scale(across, (float)offsets[i][1])));
                if (outpost_plan_slot(&g.world, site) < 0) continue;
                story_bearing(site, bearing, sizeof(bearing));
                snprintf(message, message_size, "Relay site %s. Plan [B].", bearing);
                break;
            }
        }
        break;
    case WORKER_STORY_ROAD_BACK:
        if (story->tug_tag)
            snprintf(message, message_size, "GULL-7 inbound. Listen for its crossing and the Helios receipt.");
        else if (story->survey_received)
            snprintf(message, message_size, "Helios stock %u frames. Tow a Kepler frame pod through the gap to the Helios frame hopper.",
                     (unsigned)story->frame_stock);
        break;
    default: break;
    }
    return true;
}

bool story_runtime_is_complete(void)
{
    return worker_story_is_complete(&g.worker_story);
}
