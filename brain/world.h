#ifndef SKYDIVE_BRAIN_WORLD_H
#define SKYDIVE_BRAIN_WORLD_H

/*
 * brain/world.h - Bounded semantic observation validator (TKT-032).
 *
 * Pure C11, deterministic, zero heap, fixed-size state.
 * Consumes an explicit semantic observation per frame and returns a
 * fail-closed decision:
 *   target present   -> CONTINUE
 *   target missing   -> STOP_HUNTING (latched)
 *   UI shifted       -> RESYNC
 *   login expired    -> LOGIN_FLOW (immediate re-login route)
 *   CAPTCHA          -> GUIDE_PAUSE (human required, never automated)
 *   uncertain        -> OBSERVE_MORE for at most WORLD_MAX_UNCERTAIN_STREAK,
 *                       then GUIDE_PAUSE
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WORLD_MAX_UNCERTAIN_STREAK 3u

typedef enum {
    WORLD_OBS_TARGET_PRESENT = 0,
    WORLD_OBS_TARGET_MISSING = 1,
    WORLD_OBS_SHIFTED        = 2,
    WORLD_OBS_LOGIN_EXPIRED  = 3,
    WORLD_OBS_CAPTCHA        = 4,
    WORLD_OBS_UNCERTAIN      = 5
} world_obs_state_t;

typedef enum {
    WORLD_ACTION_CONTINUE     = 0, /* target present; keep executing plan      */
    WORLD_ACTION_OBSERVE_MORE = 1, /* uncertain; bounded re-observation        */
    WORLD_ACTION_RESYNC       = 2, /* shifted UI; relocate target              */
    WORLD_ACTION_LOGIN_FLOW   = 3, /* expired login; route to re-login flow    */
    WORLD_ACTION_STOP_HUNTING = 4, /* target missing; stop searching           */
    WORLD_ACTION_GUIDE_PAUSE  = 5, /* human GUIDE pause; no automation         */
    WORLD_ACTION_IGNORE_STALE = 6  /* non-monotonic frame ignored, no mutation */
} world_action_t;

typedef enum {
    WORLD_REASON_NONE = 0,
    WORLD_REASON_TARGET_PRESENT,
    WORLD_REASON_TARGET_MISSING,
    WORLD_REASON_UI_SHIFTED,
    WORLD_REASON_LOGIN_EXPIRED,
    WORLD_REASON_CAPTCHA_REQUIRES_HUMAN,
    WORLD_REASON_UNCERTAIN_RETRY,
    WORLD_REASON_UNCERTAIN_EXHAUSTED,
    WORLD_REASON_STALE_FRAME,
    WORLD_REASON_BAD_INPUT
} world_reason_t;

typedef struct {
    uint64_t         frame_seq; /* must strictly increase after first frame */
    world_obs_state_t state;    /* explicit semantic observation            */
} world_observation_t;

typedef struct {
    world_action_t    action;
    world_reason_t    reason;
    world_obs_state_t observed;
    world_obs_state_t previous_state;
    uint64_t          frame_seq;
    uint32_t          frame_count;
    uint32_t          uncertain_streak;
    bool              target_present;
    bool              stop_hunting;
    bool              human_required;
    bool              captcha_detected;
    bool              login_expired;
    bool              automation_allowed;
    bool              stale;
    bool              has_previous_state;
    bool              state_changed;
    const char       *reason_text;
} world_decision_t;

typedef struct {
    uint64_t          last_frame_seq;
    uint32_t          frame_count;
    uint32_t          uncertain_streak;
    uint32_t          missing_count;
    uint32_t          shift_count;
    uint32_t          login_expired_count;
    uint32_t          captcha_count;
    world_obs_state_t last_state;
    bool              initialized;
    bool              target_seen;
    bool              target_present;
    bool              stop_hunting;
    bool              guide_paused;
    bool              captcha_latched;
    bool              login_flow_active;
} world_state_t;

/* Reset validator to a clean bounded state (also clears all safety latches). */
void world_init(world_state_t *st);
void world_reset(world_state_t *st);

bool world_obs_state_valid(world_obs_state_t state);

/* Validate one observation; mutates st only for accepted, valid frames. */
world_decision_t world_validate(world_state_t *st,
                                const world_observation_t *obs);

/* CAPTCHA/GUIDE/stop/stale can never automate, regardless of struct fields. */
bool world_automation_allowed(const world_decision_t *decision);

const char *world_obs_name(world_obs_state_t state);
const char *world_action_name(world_action_t action);
const char *world_reason_name(world_reason_t reason);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_BRAIN_WORLD_H */
