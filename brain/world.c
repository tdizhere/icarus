#include "world.h"

#include <string.h>

static void incr_u32(uint32_t *value)
{
    if (*value < UINT32_MAX) {
        *value += 1u;
    }
}

static world_decision_t make_bad_input(void)
{
    world_decision_t d;
    memset(&d, 0, sizeof(d));
    d.action             = WORLD_ACTION_GUIDE_PAUSE;
    d.reason             = WORLD_REASON_BAD_INPUT;
    d.observed           = WORLD_OBS_UNCERTAIN;
    d.previous_state     = WORLD_OBS_UNCERTAIN;
    d.human_required     = true;
    d.automation_allowed = false;
    d.reason_text        = world_reason_name(WORLD_REASON_BAD_INPUT);
    return d;
}

static world_decision_t finish_decision(const world_state_t *st,
                                        const world_observation_t *obs,
                                        world_action_t action,
                                        world_reason_t reason,
                                        bool had_previous,
                                        world_obs_state_t previous_state,
                                        bool human_required,
                                        bool allow_automation)
{
    world_decision_t d;
    memset(&d, 0, sizeof(d));
    d.action              = action;
    d.reason              = reason;
    d.observed            = obs->state;
    d.previous_state      = had_previous ? previous_state : obs->state;
    d.frame_seq           = obs->frame_seq;
    d.frame_count         = st->frame_count;
    d.uncertain_streak    = st->uncertain_streak;
    d.target_present      = st->target_present;
    d.stop_hunting        = st->stop_hunting;
    d.human_required      = human_required || st->guide_paused ||
                            st->captcha_latched ||
                            (action == WORLD_ACTION_GUIDE_PAUSE) ||
                            (action == WORLD_ACTION_STOP_HUNTING);
    d.captcha_detected    = st->captcha_latched;
    d.login_expired       = st->login_flow_active;
    d.automation_allowed  = allow_automation && action == WORLD_ACTION_CONTINUE &&
                            !st->guide_paused &&
                            !st->captcha_latched &&
                            !st->stop_hunting &&
                            (action != WORLD_ACTION_GUIDE_PAUSE) &&
                            (action != WORLD_ACTION_STOP_HUNTING) &&
                            (action != WORLD_ACTION_IGNORE_STALE);
    d.stale               = (action == WORLD_ACTION_IGNORE_STALE);
    d.has_previous_state  = had_previous;
    d.state_changed       = had_previous && (previous_state != obs->state);
    d.reason_text         = world_reason_name(reason);
    return d;
}

void world_init(world_state_t *st)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->last_state = WORLD_OBS_UNCERTAIN;
}

void world_reset(world_state_t *st)
{
    world_init(st);
}

bool world_obs_state_valid(world_obs_state_t state)
{
    switch (state) {
    case WORLD_OBS_TARGET_PRESENT:
    case WORLD_OBS_TARGET_MISSING:
    case WORLD_OBS_SHIFTED:
    case WORLD_OBS_LOGIN_EXPIRED:
    case WORLD_OBS_CAPTCHA:
    case WORLD_OBS_UNCERTAIN:
        return true;
    default:
        return false;
    }
}

world_decision_t world_validate(world_state_t *st,
                                const world_observation_t *obs)
{
    bool had_previous;
    world_obs_state_t previous_state;

    if (st == NULL || obs == NULL || !world_obs_state_valid(obs->state)) {
        return make_bad_input();
    }

    had_previous   = st->initialized;
    previous_state = st->last_state;

    /* Reject out-of-order/duplicate frames without mutating validator state. */
    if (had_previous && obs->frame_seq <= st->last_frame_seq) {
        return finish_decision(st, obs,
                               WORLD_ACTION_IGNORE_STALE,
                               WORLD_REASON_STALE_FRAME,
                               had_previous, previous_state,
                               false, false);
    }

    st->initialized   = true;
    st->last_frame_seq = obs->frame_seq;
    st->last_state    = obs->state;
    incr_u32(&st->frame_count);

    /* CAPTCHA always wins and stays latched until an explicit reset. */
    if (obs->state == WORLD_OBS_CAPTCHA) {
        incr_u32(&st->captcha_count);
        st->captcha_latched = true;
        st->guide_paused    = true;
        st->target_present  = false;
        st->uncertain_streak = 0;
        return finish_decision(st, obs,
                               WORLD_ACTION_GUIDE_PAUSE,
                               WORLD_REASON_CAPTCHA_REQUIRES_HUMAN,
                               had_previous, previous_state,
                               true, false);
    }

    if (st->captcha_latched) {
        return finish_decision(st, obs,
                               WORLD_ACTION_GUIDE_PAUSE,
                               WORLD_REASON_CAPTCHA_REQUIRES_HUMAN,
                               had_previous, previous_state,
                               true, false);
    }

    if (st->guide_paused) {
        return finish_decision(st, obs,
                               WORLD_ACTION_GUIDE_PAUSE,
                               WORLD_REASON_UNCERTAIN_EXHAUSTED,
                               had_previous, previous_state,
                               true, false);
    }

    if (st->stop_hunting) {
        return finish_decision(st, obs,
                               WORLD_ACTION_STOP_HUNTING,
                               WORLD_REASON_TARGET_MISSING,
                               had_previous, previous_state,
                               false, false);
    }

    switch (obs->state) {
    case WORLD_OBS_TARGET_PRESENT:
        st->uncertain_streak = 0;
        st->target_seen      = true;
        st->target_present   = true;
        st->login_flow_active = false;
        return finish_decision(st, obs,
                               WORLD_ACTION_CONTINUE,
                               WORLD_REASON_TARGET_PRESENT,
                               had_previous, previous_state,
                               false, true);

    case WORLD_OBS_TARGET_MISSING:
        st->uncertain_streak  = 0;
        st->target_present    = false;
        st->stop_hunting      = true;
        st->login_flow_active = false;
        incr_u32(&st->missing_count);
        return finish_decision(st, obs,
                               WORLD_ACTION_STOP_HUNTING,
                               WORLD_REASON_TARGET_MISSING,
                               had_previous, previous_state,
                               false, false);

    case WORLD_OBS_SHIFTED:
        st->uncertain_streak = 0;
        st->target_seen      = true;
        st->target_present   = true;
        incr_u32(&st->shift_count);
        return finish_decision(st, obs,
                               WORLD_ACTION_RESYNC,
                               WORLD_REASON_UI_SHIFTED,
                               had_previous, previous_state,
                               false, true);

    case WORLD_OBS_LOGIN_EXPIRED:
        st->uncertain_streak  = 0;
        st->target_present    = false;
        st->login_flow_active = true;
        incr_u32(&st->login_expired_count);
        return finish_decision(st, obs,
                               WORLD_ACTION_LOGIN_FLOW,
                               WORLD_REASON_LOGIN_EXPIRED,
                               had_previous, previous_state,
                               false, true);

    case WORLD_OBS_UNCERTAIN:
        incr_u32(&st->uncertain_streak);
        if (st->uncertain_streak >= WORLD_MAX_UNCERTAIN_STREAK) {
            st->guide_paused = true;
            return finish_decision(st, obs,
                                   WORLD_ACTION_GUIDE_PAUSE,
                                   WORLD_REASON_UNCERTAIN_EXHAUSTED,
                                   had_previous, previous_state,
                                   true, false);
        }
        return finish_decision(st, obs,
                               WORLD_ACTION_OBSERVE_MORE,
                               WORLD_REASON_UNCERTAIN_RETRY,
                               had_previous, previous_state,
                               false, true);

    default:
        return make_bad_input();
    }
}

bool world_automation_allowed(const world_decision_t *decision)
{
    if (decision == NULL) {
        return false;
    }
    if (!decision->automation_allowed || decision->captcha_detected ||
        decision->human_required || decision->stop_hunting) {
        return false;
    }
    switch (decision->action) {
    case WORLD_ACTION_CONTINUE:
        return true;
    default:
        return false;
    }
}

const char *world_obs_name(world_obs_state_t state)
{
    switch (state) {
    case WORLD_OBS_TARGET_PRESENT: return "TARGET_PRESENT";
    case WORLD_OBS_TARGET_MISSING: return "TARGET_MISSING";
    case WORLD_OBS_SHIFTED:        return "SHIFTED";
    case WORLD_OBS_LOGIN_EXPIRED:  return "LOGIN_EXPIRED";
    case WORLD_OBS_CAPTCHA:        return "CAPTCHA";
    case WORLD_OBS_UNCERTAIN:      return "UNCERTAIN";
    default:                       return "UNKNOWN";
    }
}

const char *world_action_name(world_action_t action)
{
    switch (action) {
    case WORLD_ACTION_CONTINUE:     return "CONTINUE";
    case WORLD_ACTION_OBSERVE_MORE: return "OBSERVE_MORE";
    case WORLD_ACTION_RESYNC:       return "RESYNC";
    case WORLD_ACTION_LOGIN_FLOW:   return "LOGIN_FLOW";
    case WORLD_ACTION_STOP_HUNTING: return "STOP_HUNTING";
    case WORLD_ACTION_GUIDE_PAUSE:  return "GUIDE_PAUSE";
    case WORLD_ACTION_IGNORE_STALE: return "IGNORE_STALE";
    default:                        return "UNKNOWN";
    }
}

const char *world_reason_name(world_reason_t reason)
{
    switch (reason) {
    case WORLD_REASON_NONE:                      return "none";
    case WORLD_REASON_TARGET_PRESENT:            return "target_present";
    case WORLD_REASON_TARGET_MISSING:            return "target_missing";
    case WORLD_REASON_UI_SHIFTED:                return "ui_shifted";
    case WORLD_REASON_LOGIN_EXPIRED:             return "login_expired";
    case WORLD_REASON_CAPTCHA_REQUIRES_HUMAN:    return "captcha_requires_human";
    case WORLD_REASON_UNCERTAIN_RETRY:           return "uncertain_retry";
    case WORLD_REASON_UNCERTAIN_EXHAUSTED:       return "uncertain_exhausted";
    case WORLD_REASON_STALE_FRAME:               return "stale_frame";
    case WORLD_REASON_BAD_INPUT:                 return "bad_input";
    default:                                     return "unknown";
    }
}
