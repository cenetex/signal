/*
 * onboarding.h — First-run guide objectives.
 * First-run teaching state plus accessors for the SIGNAL hint surface.
 */
#ifndef ONBOARDING_H
#define ONBOARDING_H

#include <stddef.h>
#include <stdbool.h>

void onboarding_load(void);
void onboarding_choose_story(bool story);
void onboarding_toggle_focus(void);
bool onboarding_story_focus(void);
void onboarding_set_touch_controls(bool touch);
bool onboarding_uses_touch_controls(void);
void onboarding_compact_guide(char *message);
void onboarding_format_controls(char *message, size_t size);
void onboarding_mark_moved(void);
void onboarding_mark_fractured(void);
void onboarding_mark_tractored(void);
void onboarding_mark_threw(void);
void onboarding_mark_hailed(int station);
void onboarding_mark_earned(void);
void onboarding_mark_docked_after_earning(void);
void onboarding_mark_viewed_trade(void);
void onboarding_mark_boosted(void);
bool onboarding_autopilot_unlocked(void);

/* Returns true and fills message with the tracked contract's next concrete
 * player step: fracture, tow to furnace, deliver, or make the upstream good. */
bool contract_step_hint(char *message, size_t message_size);

/* Returns true and fills label/message when onboarding, tracked work, a ready
 * ship upgrade, or a recommended real station contract has a timely hint. */
bool onboarding_hint(char *label, size_t label_size,
                     char *message, size_t message_size);

#endif /* ONBOARDING_H */
