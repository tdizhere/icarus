#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <wchar.h>
#include <string.h>

#include "demo.h"

/* ---------- local helpers (fail-closed, zero heap) ---------- */

static bool demo_bounded_wlen(const wchar_t *s, size_t cap, size_t *out_len)
{
    size_t i;
    if (!s || !out_len || cap == 0) return false;
    for (i = 0; i < cap; ++i) {
        if (s[i] == L'\0') {
            *out_len = i;
            return true;
        }
    }
    return false;
}

static void demo_result_reset(demo_result_t *res)
{
    if (!res) return;
    memset(res, 0, sizeof(*res));
    res->status = DEMO_ERR_BAD_INPUT;
    res->last_act_status = (int)ACT_ERR_BAD_INPUT;
    res->last_decision.verdict = SG_DENY_BAD_INPUT;
    res->last_decision.lane = SG_LANE_RED;
    res->last_decision.use_recycle_bin = false;
    res->last_decision.reason = "demo_bad_input";
}

static demo_status_t demo_status_from_verdict(sg_verdict_t verdict)
{
    switch (verdict) {
    case SG_DENY_PREEMPTED:
        return DEMO_STOPPED_PREEMPTED;
    case SG_DENY_KILLSWITCH:
        return DEMO_STOPPED_KILLSWITCH;
    default:
        return DEMO_STOPPED_DENIED;
    }
}

static sg_request_t demo_make_request(const sg_control_state_t *st,
                                      const demo_step_t        *step,
                                      int64_t                   now_qpc)
{
    sg_request_t req;
    memset(&req, 0, sizeof(req));
    req.intent_id             = step->intent_id;
    req.issued_epoch          = st->epoch;
    req.issued_qpc            = now_qpc;
    req.max_age_ms            = step->max_age_ms > 0 ? step->max_age_ms : 2000;
    req.action                = step->action;
    req.declared_scope        = step->scope;
    req.target_path           = step->target_path;
    req.target_is_dir         = step->target_is_dir;
    req.from_untrusted_screen = step->from_untrusted_screen;
    req.confirm_intent_id     = step->confirm_intent_id;
    req.user_confirmed        = step->user_confirmed;
    return req;
}

/* ---------- public API ---------- */

void demo_config_init(demo_config_t *cfg)
{
    static const wchar_t k_title[] = L"Skydive demo note";
    static const wchar_t k_body[]  = L"milk\nbread\neggs";
    size_t n;
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    n = wcslen(k_title);
    if (n >= (size_t)DEMO_TITLE_WCHARS) n = (size_t)DEMO_TITLE_WCHARS - 1u;
    memcpy(cfg->title, k_title, (n + 1u) * sizeof(wchar_t));
    n = wcslen(k_body);
    if (n >= (size_t)DEMO_BODY_WCHARS) n = (size_t)DEMO_BODY_WCHARS - 1u;
    memcpy(cfg->body, k_body, (n + 1u) * sizeof(wchar_t));
    cfg->click_x        = 400;
    cfg->click_y        = 300;
    cfg->max_age_ms     = 2000;
    cfg->base_intent_id = 100;
}

void demo_run_options_init(demo_run_options_t *opts)
{
    if (!opts) return;
    memset(opts, 0, sizeof(*opts));
    opts->dry_run = true;
    opts->allow_live_input = false;
}

bool demo_build_notepad_plan(const demo_config_t *cfg, demo_plan_t *out_plan)
{
    size_t title_len = 0, body_len = 0;
    demo_step_t *s;

    if (!out_plan) return false;
    memset(out_plan, 0, sizeof(*out_plan));
    if (!cfg) return false;
    if (!demo_bounded_wlen(cfg->title, (size_t)DEMO_TITLE_WCHARS, &title_len))
        return false;
    if (!demo_bounded_wlen(cfg->body, (size_t)DEMO_BODY_WCHARS, &body_len))
        return false;
    if (title_len == 0 || body_len == 0) return false;
    if (title_len > (size_t)ACT_MAX_TEXT_WCHARS ||
        body_len > (size_t)ACT_MAX_TEXT_WCHARS)
        return false;
    if (cfg->base_intent_id == 0) return false;

    out_plan->count = (size_t)DEMO_NOTEPAD_STEP_COUNT;

    /* Step 0: focus the Notepad editor with a left click. */
    s = &out_plan->steps[0];
    s->name                   = "focus_editor";
    s->action                 = SG_ACT_GUI_INPUT;
    s->scope                  = SG_SCOPE_APP;
    s->target_path            = NULL;
    s->target_is_dir          = false;
    s->from_untrusted_screen  = false;
    s->user_confirmed         = false;
    s->confirm_intent_id      = 0;
    s->intent_id              = cfg->base_intent_id;
    s->max_age_ms             = cfg->max_age_ms > 0 ? cfg->max_age_ms : 2000;
    s->command.kind           = ACT_CLICK_ABS;
    s->command.x              = cfg->click_x;
    s->command.y              = cfg->click_y;
    s->command.button         = ACT_BTN_LEFT;
    s->command.click_count    = 1;

    /* Step 1: type the note title as literal Unicode. */
    s = &out_plan->steps[1];
    s->name                   = "type_title";
    s->action                 = SG_ACT_GUI_INPUT;
    s->scope                  = SG_SCOPE_APP;
    s->target_path            = NULL;
    s->target_is_dir          = false;
    s->from_untrusted_screen  = false;
    s->user_confirmed         = false;
    s->confirm_intent_id      = 0;
    s->intent_id              = cfg->base_intent_id + 1u;
    s->max_age_ms             = cfg->max_age_ms > 0 ? cfg->max_age_ms : 2000;
    s->command.kind           = ACT_TYPE_UNICODE;
    s->command.text           = cfg->title;
    s->command.text_len       = 0;

    /* Step 2: paste the body (newline/tab handled as keys by the actuator). */
    s = &out_plan->steps[2];
    s->name                   = "paste_body";
    s->action                 = SG_ACT_GUI_INPUT;
    s->scope                  = SG_SCOPE_APP;
    s->target_path            = NULL;
    s->target_is_dir          = false;
    s->from_untrusted_screen  = false;
    s->user_confirmed         = false;
    s->confirm_intent_id      = 0;
    s->intent_id              = cfg->base_intent_id + 2u;
    s->max_age_ms             = cfg->max_age_ms > 0 ? cfg->max_age_ms : 2000;
    s->command.kind           = ACT_PASTE_TEXT;
    s->command.text           = cfg->body;
    s->command.text_len       = 0;

    return true;
}

demo_status_t demo_run_plan(const sg_control_state_t *st,
                            const demo_plan_t        *plan,
                            const demo_run_options_t *opts,
                            int64_t                   now_qpc,
                            demo_result_t            *out_result)
{
    demo_run_options_t defaults;
    demo_result_t res;
    demo_status_t final_status = DEMO_ERR_BAD_INPUT;
    size_t i;

    demo_result_reset(&res);
    if (!st || !plan || plan->count == 0 ||
        plan->count > (size_t)DEMO_PLAN_MAX_STEPS) {
        if (out_result) *out_result = res;
        return DEMO_ERR_BAD_INPUT;
    }

    if (!opts) {
        demo_run_options_init(&defaults);
        opts = &defaults;
    }

    /* Coordinate-only plans cannot verify the target window. Keep this API dry-run. */
    res.dry_run = true;
    if (!opts->dry_run && opts->allow_live_input) {
        if (out_result) *out_result = res;
        return DEMO_ERR_BAD_INPUT;
    }

    for (i = 0; i < plan->count; ++i) {
        const demo_step_t *step = &plan->steps[i];
        sg_request_t req;
        sg_decision_t dec;
        int rc;

        res.steps_attempted = i + 1u;
        res.stopped_at = i;
        res.actuator_called = false;
        req = demo_make_request(st, step, now_qpc);

        /* 1. Authorize the step before any actuator work. */
        dec = sg_evaluate(st, &req, now_qpc);
        res.last_decision = dec;
        if (dec.verdict != SG_ALLOW) {
            res.last_act_status = (int)ACT_ERR_DENIED;
            final_status = demo_status_from_verdict(dec.verdict);
            res.status = final_status;
            if (out_result) *out_result = res;
            return final_status;
        }

        /* 2. Actuator re-checks the gate, validates payload, then dry-runs. */
        res.actuator_called = true;
        memset(&dec, 0, sizeof(dec));
        rc = act_execute(st, &req, now_qpc, &step->command, res.dry_run, &dec);
        res.last_act_status = rc;
        res.last_decision = dec;
        if (rc != ACT_OK) {
            if (rc == ACT_ERR_DENIED ||
                dec.verdict == SG_DENY_PREEMPTED ||
                dec.verdict == SG_DENY_KILLSWITCH)
                final_status = demo_status_from_verdict(dec.verdict);
            else
                final_status = DEMO_STOPPED_ACTUATOR_ERROR;
            res.status = final_status;
            if (out_result) *out_result = res;
            return final_status;
        }
        if (dec.verdict != SG_ALLOW) {
            res.last_act_status = (int)ACT_ERR_DENIED;
            final_status = demo_status_from_verdict(dec.verdict);
            res.status = final_status;
            if (out_result) *out_result = res;
            return final_status;
        }

        res.steps_completed = i + 1u;
        res.stopped_at = i + 1u;
        if (opts->on_step_complete)
            opts->on_step_complete(i, opts->hook_user);
    }

    final_status = DEMO_OK;
    res.status = DEMO_OK;
    res.stopped_at = plan->count;
    if (out_result) *out_result = res;
    return final_status;
}

demo_status_t demo_run_notepad(const sg_control_state_t *st,
                               const demo_config_t      *cfg,
                               int64_t                   now_qpc,
                               demo_result_t            *out_result)
{
    demo_plan_t plan;
    demo_run_options_t opts;
    demo_result_t res;

    demo_result_reset(&res);
    if (!st || !cfg || !demo_build_notepad_plan(cfg, &plan)) {
        if (out_result) *out_result = res;
        return DEMO_ERR_BAD_INPUT;
    }
    demo_run_options_init(&opts);
    return demo_run_plan(st, &plan, &opts, now_qpc, out_result);
}
