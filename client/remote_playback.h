#ifndef REMOTE_PLAYBACK_H
#define REMOTE_PLAYBACK_H

#include "game_sim.h"
#include <string.h>

#define REMOTE_BUFFER_SEC 0.15f
#define REMOTE_HISTORY 6

typedef struct {
    uint32_t tick;
    float offset, rate;
} remote_clock_t;

typedef struct {
    uint32_t tick;
    vec2 pos, vel;
    float angle;
} remote_pose_t;

typedef struct {
    remote_pose_t samples[REMOTE_HISTORY];
    int count;
    vec2 correction;
    float angle_error;
} remote_path_t;

typedef struct {
    remote_path_t path;
    entity_ref_t source, target;
    uint32_t attached;
} remote_tow_path_t;

static inline void remote_tow_bind(remote_tow_path_t *tow, const tow_link_t *link) {
    if (!entity_ref_equal(link->source, tow->source) ||
        !entity_ref_equal(link->target, tow->target) ||
        link->attached_tick != tow->attached) {
        tow->path.count = 0;
        tow->source = link->source;
        tow->target = link->target;
        tow->attached = link->attached_tick;
    }
}

static inline float remote_clock_age(const remote_clock_t *clock, uint32_t tick) {
    return (int32_t)(clock->tick - tick) * SIM_DT + clock->offset;
}

static inline void remote_clock_observe(remote_clock_t *clock, uint32_t tick) {
    if (!tick || (clock->tick && (int32_t)(tick - clock->tick) <= 0)) return;
    float age = remote_clock_age(clock, tick);
    if (!clock->tick || age < -0.75f) age = -REMOTE_BUFFER_SEC;
    clock->tick = tick;
    clock->offset = age;
    clock->rate = 1.0f - clampf((age + REMOTE_BUFFER_SEC) * 0.5f, -0.05f, 0.05f);
}

static inline void remote_clock_advance(remote_clock_t *clock, float dt) {
    if (clock->tick) clock->offset += clock->rate * dt;
}

static inline remote_pose_t remote_path_sample(const remote_path_t *path,
                                               const remote_clock_t *clock,
                                               float horizon) {
    remote_pose_t pose = path->samples[0];
    for (int i = 1; i < path->count; i++) {
        remote_pose_t next = path->samples[i];
        float age = remote_clock_age(clock, pose.tick);
        float span = (next.tick - pose.tick) * SIM_DT;
        if (age < span) {
            float t = clampf(age / span, 0.0f, 1.0f);
            pose.pos = v2_add(pose.pos, v2_scale(v2_sub(next.pos, pose.pos), t));
            pose.vel = v2_add(pose.vel, v2_scale(v2_sub(next.vel, pose.vel), t));
            pose.angle = lerp_angle(pose.angle, next.angle, t);
            break;
        }
        pose = next;
    }
    if (pose.tick == path->samples[path->count - 1].tick) {
        float age = clampf(remote_clock_age(clock, pose.tick), 0.0f, horizon);
        pose.pos = v2_add(pose.pos, v2_scale(pose.vel, age));
    }
    pose.pos = v2_add(pose.pos, path->correction);
    pose.angle = wrap_angle(pose.angle + path->angle_error);
    return pose;
}

static inline void remote_path_advance(remote_path_t *path, float dt) {
    float decay = expf(-dt / REMOTE_BUFFER_SEC);
    path->correction = v2_scale(path->correction, decay);
    path->angle_error *= decay;
}

static inline bool remote_path_push(remote_path_t *path, remote_clock_t *clock,
                                    remote_pose_t next, float horizon, bool reset) {
    if (path->count && (int32_t)(next.tick - path->samples[path->count - 1].tick) <= 0)
        return false;
    remote_clock_observe(clock, next.tick);
    remote_pose_t before = {0};
    if (path->count && !reset) {
        before = remote_path_sample(path, clock, horizon);
        remote_pose_t prev = path->samples[path->count - 1];
        float dt = (next.tick - prev.tick) * SIM_DT;
        vec2 expected = v2_add(prev.pos, v2_scale(prev.vel, dt));
        reset = dt > horizon + REMOTE_BUFFER_SEC ||
                v2_len_sq(v2_sub(expected, next.pos)) > 256.0f * 256.0f;
    }
    if (reset) path->count = 0;
    if (path->count == REMOTE_HISTORY) {
        memmove(path->samples, path->samples + 1,
                (--path->count) * sizeof(path->samples[0]));
    }
    path->samples[path->count++] = next;
    path->correction = v2(0, 0);
    path->angle_error = 0;
    if (path->count > 1) {
        remote_pose_t after = remote_path_sample(path, clock, horizon);
        path->correction = v2_sub(before.pos, after.pos);
        path->angle_error = wrap_angle(before.angle - after.angle);
    }
    return true;
}

#endif
