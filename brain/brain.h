#ifndef SKYDIVE_BRAIN_H
#define SKYDIVE_BRAIN_H

#include <stdbool.h>
#include <stdint.h>
#include "safety_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * TKT-033 bounded recovery controller.
 *
 * One step may use at most BR_MAX_ATTEMPTS attempts and at most
 * BR_TIMEOUT_TICKS monotonic ticks (1 tick == 1 ms). Attempt 1 uses the
 * primary visual path; retries use the alternate visual path. A failed final
 * attempt, timeout, uncertain observation, invalid call, or non-monotonic tick
 * fails closed into BR_STATE_GUIDE. GUIDE is sticky and requires an explicit
 * br_reset() before another step can start.
 *
 * Zero dynamic storage: the caller owns the fixed-size controller struct.
 */
#define BR_MAX_ATTEMPTS  3u
#define BR_TIMEOUT_TICKS 15000u

/* Routing suggestions never authorize an action; sg_evaluate remains mandatory. */
typedef enum {
    BR_ROUTE_DENY = 0,
    BR_ROUTE_EXECUTE = 1,
    BR_ROUTE_GUIDE = 2,
    BR_ROUTE_CONFIRM = 3
} br_route_t;

br_route_t br_route(sg_action_t action, unsigned confidence_percent,
                    bool fresh_observation);

typedef enum {
    BR_STATE_IDLE   = 0, /* no active step */
    BR_STATE_ACTIVE = 1, /* step in progress */
    BR_STATE_GUIDE  = 2  /* paused for human takeover; reset required */
} br_state_t;

typedef enum {
    BR_PATH_PRIMARY   = 0,
    BR_PATH_ALTERNATE = 1
} br_path_t;

typedef enum {
    BR_OUTCOME_SUCCESS   = 0,
    BR_OUTCOME_FAILED    = 1,
    BR_OUTCOME_UNCERTAIN = 2
} br_outcome_t;

typedef enum {
    BR_REASON_NONE                = 0,
    BR_REASON_RETRY               = 1,
    BR_REASON_SUCCESS             = 2,
    BR_REASON_ATTEMPTS_EXHAUSTED  = 3,
    BR_REASON_TIMEOUT             = 4,
    BR_REASON_UNCERTAIN           = 5,
    BR_REASON_NON_MONOTONIC       = 6,
    BR_REASON_BAD_INPUT           = 7
} br_reason_t;

typedef enum {
    BR_DECISION_IDLE     = 0, /* controller idle, no step active */
    BR_DECISION_CONTINUE = 1, /* active step, perform/wait on c->path */
    BR_DECISION_RETRY    = 2, /* next attempt scheduled on alternate path */
    BR_DECISION_GUIDE    = 3, /* paused, show GUIDE takeover overlay */
    BR_DECISION_COMPLETE = 4  /* step succeeded; controller returned idle */
} br_decision_t;

typedef struct {
    br_state_t   state;
    br_path_t    path;             /* path for current/next attempt */
    uint8_t      attempts;         /* attempts consumed in current step */
    br_reason_t  reason;           /* reason for last transition */
    uint64_t     step_started_tick; /* monotonic tick of br_start */
    uint64_t     last_tick;        /* last accepted monotonic tick */
    bool         tick_seen;        /* false only before first accepted tick */
} br_controller_t;

/* Initialize all state, including the monotonic tick baseline. */
void br_init(br_controller_t *c);

/* Explicit reset: clears GUIDE lockout/step state, preserves tick baseline. */
void br_reset(br_controller_t *c);

/* Begin a new step. Only valid from IDLE; returns GUIDE on invalid input. */
br_decision_t br_start(br_controller_t *c, uint64_t now_tick);

/* Advance the monotonic clock; enforces the 15 s deadline while ACTIVE. */
br_decision_t br_tick(br_controller_t *c, uint64_t now_tick);

/* Report the current attempt's outcome and obtain the next decision. */
br_decision_t br_report(br_controller_t *c, uint64_t now_tick,
                        br_outcome_t outcome);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_BRAIN_H */
