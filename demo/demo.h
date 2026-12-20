#ifndef SKYDIVE_DEMO_H
#define SKYDIVE_DEMO_H

/*
 * demo.h - deterministic, fail-closed Notepad workflow dry-run demo.
 *
 * Pure C11 + Win32, zero heap, zero DB.
 * Every step is authorized by safety_gate BEFORE act_execute() is called.
 * Default execution is dry-run: no real mouse, keyboard, or clipboard input.
 * Live input is rejected because coordinate plans cannot verify focus.
 * Any denied step, human preemption, or kill-switch stops the plan at once.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "safety_gate.h"
#include "actuator.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEMO_PLAN_MAX_STEPS     8
#define DEMO_NOTEPAD_STEP_COUNT 3
#define DEMO_TITLE_WCHARS       64
#define DEMO_BODY_WCHARS        256

typedef struct {
    wchar_t  title[DEMO_TITLE_WCHARS];
    wchar_t  body[DEMO_BODY_WCHARS];
    int32_t  click_x;
    int32_t  click_y;
    int64_t  max_age_ms;
    uint64_t base_intent_id;
} demo_config_t;

typedef struct {
    const char   *name;              /* static ASCII label */
    sg_action_t   action;
    sg_scope_t    scope;
    const wchar_t *target_path;      /* optional */
    bool          target_is_dir;
    bool          from_untrusted_screen;
    bool          user_confirmed;
    uint64_t      confirm_intent_id;
    uint64_t      intent_id;
    int64_t       max_age_ms;
    act_command_t command;
} demo_step_t;

typedef struct {
    demo_step_t steps[DEMO_PLAN_MAX_STEPS];
    size_t      count;
} demo_plan_t;

typedef enum {
    DEMO_OK                     = 0,
    DEMO_STOPPED_DENIED         = 1, /* safety_gate / actuator denied step */
    DEMO_STOPPED_PREEMPTED      = 2, /* physical human preemption */
    DEMO_STOPPED_KILLSWITCH     = 3, /* double-Escape kill-switch active */
    DEMO_STOPPED_ACTUATOR_ERROR = 4, /* payload or injection validation error */
    DEMO_ERR_BAD_INPUT          = 5  /* NULL/empty/oversized plan arguments */
} demo_status_t;

typedef struct {
    demo_status_t status;
    size_t        steps_completed;
    size_t        steps_attempted;
    size_t        stopped_at;            /* index of stopping step, or count */
    bool          dry_run;               /* effective mode used */
    bool          actuator_called;       /* last attempted step reached act_execute */
    int           last_act_status;
    sg_decision_t last_decision;
} demo_result_t;

/* Hook fired after each successfully completed step. May update control state. */
typedef void (*demo_step_hook_fn)(size_t completed_index, void *user);

typedef struct {
    bool               dry_run;          /* default true */
    bool               allow_live_input; /* live coordinate plans are rejected */
    demo_step_hook_fn  on_step_complete;
    void              *hook_user;
} demo_run_options_t;

/* Fail-closed defaults: Notepad note payload, dry-run on, live input off. */
void demo_config_init(demo_config_t *cfg);
void demo_run_options_init(demo_run_options_t *opts);

/*
 * Build the deterministic 3-step Notepad plan:
 *   0. focus_editor : ACT_CLICK_ABS at (click_x, click_y)
 *   1. type_title   : ACT_TYPE_UNICODE title
 *   2. paste_body   : ACT_PASTE_TEXT body
 * All steps are SG_ACT_GUI_INPUT / SG_SCOPE_APP with sequential intent_ids.
 * Plan step text pointers alias cfg->title / cfg->body; keep cfg alive.
 * Returns false (and clears out_plan) on NULL/empty/unterminated payload.
 */
bool demo_build_notepad_plan(const demo_config_t *cfg, demo_plan_t *out_plan);

/*
 * Run a plan in order. For each step:
 *   1. Build a fresh request bound to st->epoch and now_qpc.
 *   2. Pre-authorize with sg_evaluate(); stop on any non-SG_ALLOW verdict.
 *   3. Execute via act_execute() with effective dry_run (gate re-checked).
 *   4. Stop immediately on denial, preemption, kill-switch, or actuator error.
 * opts == NULL uses fail-closed defaults. Live coordinate plans are rejected.
 */
demo_status_t demo_run_plan(const sg_control_state_t *st,
                            const demo_plan_t        *plan,
                            const demo_run_options_t *opts,
                            int64_t                   now_qpc,
                            demo_result_t            *out_result);

/* Convenience wrapper: builds the default Notepad plan and runs it dry-run. */
demo_status_t demo_run_notepad(const sg_control_state_t *st,
                               const demo_config_t      *cfg,
                               int64_t                   now_qpc,
                               demo_result_t            *out_result);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_DEMO_H */
