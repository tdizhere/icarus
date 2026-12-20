#ifndef SKYDIVE_ALLOWLIST_H
#define SKYDIVE_ALLOWLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "safety_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Optional, fail-closed allowlist for low-stakes Recycle-Bin deletes that
 * target strictly-descendant entries of explicit sandbox folder prefixes.
 * Disabled by default: RED-lane actions stay draft-and-pause until a human
 * confirms the matching intent_id.
 *
 * All storage is fixed-size in the config struct. No dynamic allocation.
 */
#define AL_MAX_PREFIXES       8
#define AL_MAX_PREFIX_CHARS   SKYDIVE_MAX_PATH_WCHARS

typedef struct {
    bool    enabled;                                      /* false by default */
    size_t  prefix_count;
    wchar_t prefixes[AL_MAX_PREFIXES][AL_MAX_PREFIX_CHARS];
} al_config_t;

typedef enum {
    AL_RESULT_BLOCKED        = 0, /* hard-denied (never allowlisted) */
    AL_RESULT_DRAFT_AND_PAUSE = 1, /* RED unconfirmed, allowlist off */
    AL_RESULT_ALLOWED        = 2, /* normal safety_gate allow, no allowlist */
    AL_RESULT_ALLOWLISTED    = 3  /* sandbox Recycle-Bin delete via opt-in */
} al_outcome_t;

typedef struct {
    sg_decision_t decision;
    al_outcome_t  outcome;
    bool          allowlist_used;
} al_result_t;

/* Fail-closed default: disabled, zero prefixes. */
void al_config_init(al_config_t *cfg);

/*
 * Register one explicit sandbox folder prefix. Rejects empty input, wildcards,
 * UNC/device paths, drive roots, and protected/system/vault paths. Returns
 * true only when the canonical, boundary-safe prefix was stored.
 */
bool al_add_sandbox_prefix(al_config_t *cfg, const wchar_t *prefix);

/* True only for a non-protected strict descendant of a configured prefix. */
bool al_target_in_sandbox(const al_config_t *cfg, const wchar_t *target_path);

/*
 * Evaluate through sg_evaluate first, preserving every hard block. Only when
 * the allowlist is explicitly enabled AND the request is an unconfirmed
 * RECYCLE-BIN DELETE of a single file or explicitly folder-scoped directory
 * strictly inside a configured sandbox prefix may the allowlist synthesize the
 * intent_id-bound confirmation and re-run sg_evaluate. Every non-delete RED
 * action, protected path, bulk op, untrusted screen request, preemption,
 * kill-switch, and stale epoch/QPC stays blocked.
 */
al_result_t al_evaluate(const al_config_t      *cfg,
                        const sg_control_state_t *st,
                        const sg_request_t       *req,
                        int64_t                   now_qpc);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_ALLOWLIST_H */
