#include "test_harness.h"

#include "story_loop.h"
#include "broken_corridor.h"
#include <stdlib.h>

TEST(test_corridor_requires_a_working_relay_at_the_weak_point)
{
    station_t *stations = calloc(MAX_STATIONS, sizeof(*stations));
    ASSERT(stations != NULL);
    stations[1].pos = v2(0, 2400);
    stations[2].pos = v2(0, 15000);
    stations[1].signal_range = 8500;
    stations[2].signal_range = 4500;
    ASSERT(!corridor_open(stations));
    ASSERT(corridor_in_lane(stations, v2(0, 10638)));
    ASSERT(!corridor_in_lane(stations, v2(3000, 10638)));
    station_t *relay = &stations[SIGNAL_FIRST_OUTPOST_INDEX];
    relay->signal_range = 6000;
    relay->pos = v2(0, 9000);
    relay->signal_connected = true;
    relay->planned = true;
    ASSERT(!corridor_open(stations));
    relay->planned = false;
    relay->scaffold = true;
    ASSERT(!corridor_open(stations));
    relay->scaffold = false;
    ASSERT(corridor_open(stations));
    relay->signal_connected = false;
    ASSERT(!corridor_open(stations));
    relay->signal_connected = true;
    relay->pos = v2(0, 7000);
    ASSERT(!corridor_open(stations));
    free(stations);
}

TEST(test_story_loop_guides_a_complete_worker_journey)
{
    worker_story_state_t story = {0};
    char label[64];
    char message[256];

    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_CALL);
    ASSERT(worker_story_directive(&story, label, sizeof(label),
                                  message, sizeof(message)));
    ASSERT_STR_EQ(label, "STORY // THE CALL");
    ASSERT(strstr(message, "KRX-472") != NULL);
    ASSERT(strstr(message, "Helios") != NULL);

    ASSERT(worker_story_mark_hail(&story, 2));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_MENTOR);
    ASSERT(worker_story_mark_hail(&story, 1));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_THRESHOLD);
    ASSERT(worker_story_mark_signal_gap(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_ORDEAL);
    ASSERT(worker_story_mark_hail(&story, SIGNAL_FREEPORT_STATION_INDEX));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_APPROACH);
    ASSERT(worker_story_mark_outpost_placed(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_REWARD);
    ASSERT(worker_story_mark_outpost_active(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_ROAD_BACK);
    ASSERT(worker_story_mark_delivery(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_RETURN);
    ASSERT(!worker_story_mark_dock(&story, 1));
    ASSERT(worker_story_mark_dock(&story, 0));
    ASSERT(worker_story_is_complete(&story));
    ASSERT(!worker_story_directive(&story, label, sizeof(label),
                                   message, sizeof(message)));
}

TEST(test_story_loop_keeps_character_beats_in_story_order)
{
    worker_story_state_t story = {0};

    ASSERT(!worker_story_mark_hail(&story, SIGNAL_FREEPORT_STATION_INDEX));
    ASSERT(!worker_story_mark_hail(&story, 1));
    ASSERT(!worker_story_mark_signal_gap(&story));
    ASSERT(!worker_story_mark_outpost_placed(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_CALL);

    ASSERT(worker_story_mark_hail(&story, 2));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_MENTOR);
    ASSERT(!worker_story_mark_hail(&story, SIGNAL_FREEPORT_STATION_INDEX));
    ASSERT(worker_story_mark_hail(&story, 1));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_THRESHOLD);
    ASSERT(worker_story_mark_signal_gap(&story));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_ORDEAL);
}

TEST(test_story_loop_requires_built_route_before_public_return)
{
    worker_story_state_t story = {0};

    ASSERT(!worker_story_mark_outpost_active(&story));
    ASSERT(!worker_story_mark_delivery(&story));
    ASSERT(!worker_story_mark_dock(&story, 0));

    story.flags = WORKER_STORY_HELIOS_HAILED |
                  WORKER_STORY_KEPLER_HAILED |
                  WORKER_STORY_SIGNAL_GAP_CROSSED |
                  WORKER_STORY_BLACKGLASS_HAILED;
    ASSERT(worker_story_mark_outpost_placed(&story));
    ASSERT(worker_story_mark_outpost_active(&story));
    ASSERT(worker_story_mark_delivery(&story));
    ASSERT(worker_story_mark_dock(&story, 0));
    ASSERT((story.flags & WORKER_STORY_ROUTE_PROVEN) != 0u);
    ASSERT((story.flags & WORKER_STORY_RETURNED_PROSPECT) != 0u);
}

TEST(test_story_loop_names_each_character_at_their_turn)
{
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_CALL),
                  "HELIOS") != NULL);
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_CALL),
                  "KRX-472") != NULL);
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_MENTOR),
                  "KEPLER") != NULL);
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_ORDEAL),
                  "BLACKGLASS") != NULL);
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_REWARD),
                  "GULL-7") != NULL);
    ASSERT(strstr(worker_story_transition_line(WORKER_STORY_RETURN),
                  "route-builder") != NULL);
}

TEST(test_corridor_survey_recovers_after_cancellation_and_reconnect)
{
    worker_story_state_t story = {.flags = WORKER_STORY_HELIOS_HAILED |
                                          WORKER_STORY_KEPLER_HAILED};
    ASSERT(!worker_story_survey(&story, false, CORRIDOR_ONLINE));
    ASSERT(worker_story_survey(&story, true, CORRIDOR_NO_SITE));
    ASSERT(worker_story_mark_hail(&story, SIGNAL_FREEPORT_STATION_INDEX));
    ASSERT(worker_story_survey(&story, false, CORRIDOR_PLANNED));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_REWARD);
    ASSERT(worker_story_survey(&story, false, CORRIDOR_NO_SITE));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_APPROACH);
    ASSERT_EQ_INT(story.flags, 31); /* Legacy saves retain the placement milestone. */
    ASSERT(!worker_story_mark_delivery(&story));
    ASSERT(worker_story_survey(&story, false, CORRIDOR_ONLINE));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_ROAD_BACK);
    ASSERT(!worker_story_survey(&story, false, CORRIDOR_ONLINE));
    story.watched_crossing = true;
    ASSERT(worker_story_survey(&story, false, CORRIDOR_PLANNED));
    ASSERT(!story.watched_crossing);
    ASSERT_EQ_INT(story.flags, 63);
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_REWARD);
    ASSERT(!worker_story_mark_delivery(&story));
    ASSERT(worker_story_survey(&story, false, CORRIDOR_ONLINE));
    ASSERT(worker_story_mark_delivery(&story));
    ASSERT(!worker_story_survey(&story, false, CORRIDOR_NO_SITE));
    ASSERT_EQ_INT(worker_story_beat(&story), WORKER_STORY_RETURN);
}

void register_story_loop_tests(void)
{
    RUN(test_corridor_survey_recovers_after_cancellation_and_reconnect);
    RUN(test_corridor_requires_a_working_relay_at_the_weak_point);
    RUN(test_story_loop_guides_a_complete_worker_journey);
    RUN(test_story_loop_keeps_character_beats_in_story_order);
    RUN(test_story_loop_requires_built_route_before_public_return);
    RUN(test_story_loop_names_each_character_at_their_turn);
}
