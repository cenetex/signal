/*
 * world_draw.h -- World-space rendering: camera/frustum, VFX, ships,
 * asteroids, stations, and multiplayer players.
 * Split from main.c for Phase 3 refactoring.
 */
#ifndef WORLD_DRAW_H
#define WORLD_DRAW_H

#include "types.h"

/* --- Camera / frustum culling --- */
void set_camera_bounds(vec2 camera, float half_w, float half_h);
bool on_screen(float x, float y, float radius);
int  lod_segments(int base_segments, float radius);

/* Frustum bounds (set by set_camera_bounds, read by render_world) */
float cam_left(void);
float cam_right(void);
float cam_top(void);
float cam_bottom(void);

/* --- Asteroid helpers --- */
float asteroid_profile(const asteroid_t* asteroid, float angle);

/* Number of rectangle "spikes" a crystal asteroid renders with — 3 for
 * fragments and small clusters, 5 for the larger ones. Same math is
 * used by the AABB / hit-test code if any. */
int  crystal_spike_count(const asteroid_t *a);

/* Float-RGB grade tint for sokol_gl callers. Delegates to the canonical
 * mining_grade_rgb_f in shared/mining.h. UI code should call that directly
 * instead of routing grade colors through world_draw. */
void grade_tint(uint8_t grade, float *r, float *g, float *b);

/* --- World object drawing --- */
void world_draw_begin_frame(void);
void draw_background(vec2 camera);
void draw_asteroids(void);
void draw_cargo_pods(void);
void draw_station(const station_t* station, bool is_current, bool is_nearby);
void draw_station_rings(const station_t* station, bool is_current, bool is_nearby);
bool local_tractor_visible(void);
bool local_beam_visible(void);
bool local_beam_contact_current(void);
bool local_beam_hit_visible(void);
void draw_ship_tractor_field(void);
void draw_ship(void);
void draw_hull_preview(hull_class_t hull, float cx, float cy,
                       float width, float height);
void draw_death_wreckage(void);
void draw_npc_ship(const npc_ship_t* npc);
void draw_npc_mining_beam(const npc_ship_t* npc);
void draw_npc_ships(void);
void draw_hopper_tractors(void);
/* Strong, cargo-colored intake marker shown only while the local ship is
 * towing a whole cargo pod. */
void draw_towed_cargo_hopper_guides(void);
void draw_beam(void);
void draw_collision_sparks(void);
void draw_spark_burst(vec2 pos, float intensity, bool red, float seed);
void draw_autopilot_path(void);
bool cargo_pod_tractor_source_pos(const cargo_pod_t *pod, vec2 *out_source);
void draw_towed_tethers(void);

/* --- Module visuals --- */
void module_color_fn(module_type_t type, float *r, float *g, float *b);

/* --- Scaffolds --- */
void draw_scaffolds(void);
void draw_scaffold_tether(void);
void draw_shipyard_intake_beams(void);
void draw_placement_reticle(void);

/* --- Signal field helpers --- */
void draw_signal_borders(void);
float world_signal_visual_saturation_at(vec2 pos, void *user);
float world_signal_visual_base_saturation(void);
float world_signal_visual_cue_saturation(void);
float world_signal_visual_player_saturation(void);

/* --- Compass ring --- */
void draw_compass_ring(void);

/* --- In-world yellow ring at the tracked contract's next objective --- */
void draw_tracked_contract_highlight(void);

/* --- Multiplayer rendering --- */
void draw_remote_players(void);
void draw_callsigns(void);
void draw_npc_chatter(void);

/* --- Sell FX: floating "+N" popups on SIM_EVENT_SELL --- */
void spawn_sell_fx(const vec2 *origin, int amount, mining_grade_t grade, bool by_contract);
void update_sell_fx(float dt);
void draw_sell_fx(void);

/* --- Damage FX: floating "-N" popups + red vignette on SIM_EVENT_DAMAGE
 * for the local player. Mirrors sell_fx but tighter lifetime and a
 * single hot color. spawn_damage_fx is a no-op when amount <= 0. */
void spawn_damage_fx(const vec2 *origin, int amount);
void update_damage_fx(float dt);
void draw_damage_fx(void);
/* Red border vignette pulsed on the receiver's HUD for ~0.4s after a
 * damage event. Driven by g.damage_flash_timer, decremented in
 * update_damage_fx. */
void draw_damage_flash(float screen_w, float screen_h);

#endif /* WORLD_DRAW_H */
