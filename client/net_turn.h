#ifndef NET_TURN_H
#define NET_TURN_H

#include <stdbool.h>
#include <stdint.h>
#include "math_util.h"

#define NET_REPLAY_FRAME_CAP 512

typedef struct {
    uint16_t seq;
    uint16_t age;
    float delta;
} net_turn_step_t;

typedef struct {
    net_turn_step_t steps[NET_REPLAY_FRAME_CAP];
    uint16_t next, count;
    uint16_t edge_seq;
    float turn;
    float correction;
} net_turn_t;

static inline void net_turn_reset(net_turn_t *history) {
    history->next = history->count = history->edge_seq = 0;
    history->turn = history->correction = 0.0f;
}

static inline float net_turn_predict(net_turn_t *history, uint16_t seq,
                                     float turn, float before, float angle,
                                     float max_step) {
    if (turn != history->turn) {
        history->edge_seq = seq;
        history->turn = turn;
        history->correction = 0.0f;
        history->count = 0;
    }
    if (turn != 0.0f) {
        int prev = (history->next + NET_REPLAY_FRAME_CAP - 1) % NET_REPLAY_FRAME_CAP;
        const net_turn_step_t *last = &history->steps[prev];
        uint16_t age = 0;
        if (history->count && last->seq == seq)
            age = last->age == UINT16_MAX ? UINT16_MAX : (uint16_t)(last->age + 1u);
        float delta = wrap_angle(angle - before);
        history->steps[history->next] = (net_turn_step_t){
            .seq = seq,
            .age = age,
            .delta = delta,
        };
        history->next = (history->next + 1) % NET_REPLAY_FRAME_CAP;
        if (history->count < NET_REPLAY_FRAME_CAP) history->count++;
        if (delta != 0.0f) max_step = fabsf(delta) * 0.25f;
    }
    if (history->correction == 0.0f) return angle;
    float step = clampf(history->correction, -max_step, max_step);
    history->correction -= step;
    if (turn == 0.0f && history->correction == 0.0f)
        history->edge_seq = 0;
    return wrap_angle(angle + step);
}

static inline bool net_input_step_pending(uint16_t seq, uint16_t step_age,
                                          uint16_t ack, uint32_t ack_age) {
    if (seq == ack) return step_age > ack_age;
    return seq != 0 && (int16_t)(seq - ack) > 0;
}

static inline float net_turn_reconcile(net_turn_t *history, uint16_t ack,
                                       uint32_t applied, uint32_t snapshot,
                                       float before, float authority,
                                       float replayed) {
    if (!history->edge_seq) return replayed;
    if (!ack || (int16_t)(ack - history->edge_seq) < 0) return before;

    float pending = 0.0f;
    if (history->turn != 0.0f) {
        /* The snapshot includes the first step at the acknowledged apply tick. */
        uint32_t age = snapshot - applied;
        if (!applied || (int32_t)age < 0) return before;
        for (int i = 1; i <= history->count; i++) {
            int index = (history->next + NET_REPLAY_FRAME_CAP - i) % NET_REPLAY_FRAME_CAP;
            const net_turn_step_t *step = &history->steps[index];
            if (!net_input_step_pending(step->seq, step->age, ack, age)) {
                if (step->seq != ack) return before;
                break;
            }
            if (i == history->count) return before;
            pending += step->delta;
        }
    }
    history->correction = wrap_angle((authority - before) + pending);
    if (history->turn == 0.0f && history->correction == 0.0f)
        history->edge_seq = 0;
    return before;
}

#endif
