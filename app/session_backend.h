#ifndef ICARUS_SESSION_BACKEND_H
#define ICARUS_SESSION_BACKEND_H

#include <stddef.h>
#include <stdint.h>
#include "risk_policy.h"

/* Internal normalized result. Coordinates refer to the supplied image. */
typedef enum { SESSION_GUIDE, SESSION_CLICK, SESSION_TYPE, SESSION_KEY, SESSION_DONE } session_kind_t;
typedef struct {
    session_kind_t kind;
    rp_risk_t risk;
    unsigned x, y;
    wchar_t text[256];
    uint16_t vk;
    uint64_t reserved_tick_ms;
} session_action_t;

/* Synchronous provider adapter, called only from the session worker thread. */
int session_plan(const char *task, const uint8_t *bgra, unsigned width,
                 unsigned height, session_action_t *out);

#endif
