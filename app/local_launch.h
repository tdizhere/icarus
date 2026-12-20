#ifndef ICARUS_LOCAL_LAUNCH_H
#define ICARUS_LOCAL_LAUNCH_H

#include "safety_gate.h"

typedef enum {
    LL_NOT_HANDLED, LL_NOT_INSTALLED, LL_FAILED, LL_OPENED
} ll_status_t;

/* Call only with the original user task, never a model-generated action. */
ll_status_t ll_open_requested_app(const char *task, const sg_control_state_t *control,
                                  int64_t now_qpc);
int ll_is_spotify_request(const char *task);
/* Recognizes a standalone request to open a supported installed application. */
int ll_is_app_request(const char *task);

#endif
