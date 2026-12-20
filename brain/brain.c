#include "brain.h"

br_route_t br_route(sg_action_t action, unsigned confidence_percent,
                    bool fresh_observation)
{
    sg_lane_t lane;
    if ((unsigned int)action > (unsigned int)SG_ACT_GUI_INPUT ||
        confidence_percent > 100u) return BR_ROUTE_DENY;
    lane = sg_classify_lane(action);
    if (!fresh_observation) return BR_ROUTE_GUIDE;
    if (lane == SG_LANE_RED) return BR_ROUTE_CONFIRM;
    if (confidence_percent < 80u) return BR_ROUTE_GUIDE;
    return BR_ROUTE_EXECUTE;
}

static br_decision_t br_force_guide(br_controller_t *c, br_reason_t reason)
{
    c->state = BR_STATE_GUIDE;
    c->reason = reason;
    return BR_DECISION_GUIDE;
}

/*
 * Enforce monotonic ticks. A backwards tick fails closed into GUIDE unless
 * already there (existing GUIDE reason is preserved). Forward/equal ticks
 * update the baseline even while IDLE/GUIDE so reset cannot rewind time.
 */
static bool br_accept_tick(br_controller_t *c, uint64_t now_tick)
{
    if (c->tick_seen && now_tick < c->last_tick) {
        if (c->state != BR_STATE_GUIDE) {
            c->state = BR_STATE_GUIDE;
            c->reason = BR_REASON_NON_MONOTONIC;
        }
        return false;
    }
    c->last_tick = now_tick;
    c->tick_seen = true;
    return true;
}

static bool br_timed_out(const br_controller_t *c, uint64_t now_tick)
{
    return (now_tick - c->step_started_tick) >= (uint64_t)BR_TIMEOUT_TICKS;
}

void br_init(br_controller_t *c)
{
    if (!c) return;
    c->state = BR_STATE_IDLE;
    c->path = BR_PATH_PRIMARY;
    c->attempts = 0u;
    c->reason = BR_REASON_NONE;
    c->step_started_tick = 0u;
    c->last_tick = 0u;
    c->tick_seen = false;
}

void br_reset(br_controller_t *c)
{
    if (!c) return;
    c->state = BR_STATE_IDLE;
    c->path = BR_PATH_PRIMARY;
    c->attempts = 0u;
    c->reason = BR_REASON_NONE;
    c->step_started_tick = 0u;
    /* Keep last_tick/tick_seen so monotonic time cannot rewind across reset. */
}

br_decision_t br_start(br_controller_t *c, uint64_t now_tick)
{
    if (!c) return BR_DECISION_GUIDE;

    if (c->state == BR_STATE_GUIDE) {
        (void)br_accept_tick(c, now_tick);
        return BR_DECISION_GUIDE;
    }
    if (!br_accept_tick(c, now_tick)) return BR_DECISION_GUIDE;
    if (c->state != BR_STATE_IDLE) {
        return br_force_guide(c, BR_REASON_BAD_INPUT);
    }

    c->state = BR_STATE_ACTIVE;
    c->path = BR_PATH_PRIMARY;
    c->attempts = 1u;
    c->reason = BR_REASON_NONE;
    c->step_started_tick = now_tick;
    return BR_DECISION_CONTINUE;
}

br_decision_t br_tick(br_controller_t *c, uint64_t now_tick)
{
    if (!c) return BR_DECISION_GUIDE;

    if (c->state == BR_STATE_GUIDE) {
        (void)br_accept_tick(c, now_tick);
        return BR_DECISION_GUIDE;
    }
    if (!br_accept_tick(c, now_tick)) return BR_DECISION_GUIDE;

    if (c->state == BR_STATE_ACTIVE) {
        if (br_timed_out(c, now_tick)) {
            return br_force_guide(c, BR_REASON_TIMEOUT);
        }
        return BR_DECISION_CONTINUE;
    }
    return BR_DECISION_IDLE;
}

br_decision_t br_report(br_controller_t *c, uint64_t now_tick,
                        br_outcome_t outcome)
{
    if (!c) return BR_DECISION_GUIDE;

    if (outcome != BR_OUTCOME_SUCCESS &&
        outcome != BR_OUTCOME_FAILED &&
        outcome != BR_OUTCOME_UNCERTAIN) {
        if (c->state != BR_STATE_GUIDE) {
            return br_force_guide(c, BR_REASON_BAD_INPUT);
        }
        return BR_DECISION_GUIDE;
    }

    if (c->state == BR_STATE_GUIDE) {
        (void)br_accept_tick(c, now_tick);
        return BR_DECISION_GUIDE;
    }
    if (!br_accept_tick(c, now_tick)) return BR_DECISION_GUIDE;
    if (c->state != BR_STATE_ACTIVE) {
        return br_force_guide(c, BR_REASON_BAD_INPUT);
    }

    /* Deadline and uncertainty fail closed before accepting any outcome. */
    if (br_timed_out(c, now_tick)) {
        return br_force_guide(c, BR_REASON_TIMEOUT);
    }
    if (outcome == BR_OUTCOME_UNCERTAIN) {
        return br_force_guide(c, BR_REASON_UNCERTAIN);
    }
    if (outcome == BR_OUTCOME_SUCCESS) {
        c->state = BR_STATE_IDLE;
        c->reason = BR_REASON_SUCCESS;
        return BR_DECISION_COMPLETE;
    }

    if (c->attempts == 0u) {
        return br_force_guide(c, BR_REASON_BAD_INPUT);
    }
    if (c->attempts >= BR_MAX_ATTEMPTS) {
        return br_force_guide(c, BR_REASON_ATTEMPTS_EXHAUSTED);
    }

    ++c->attempts;
    c->path = BR_PATH_ALTERNATE;
    c->reason = BR_REASON_RETRY;
    return BR_DECISION_RETRY;
}
