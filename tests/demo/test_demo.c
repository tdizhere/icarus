/*
 * test_demo.c - deterministic dry-run tests for demo.h / demo.c.
 * Pure C11 + Win32, zero external framework, zero heap.
 * Every actuator path runs with dry_run == true; no real inputs are injected.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "demo.h"

#define QPC_FREQ     10000000LL
#define TICKS_PER_MS (QPC_FREQ / 1000LL)
#define ESC_MS       500LL
#define NOW_QPC      (1000000LL * TICKS_PER_MS)

static int g_total  = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) ++g_failed;
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
}

static void init_state(sg_control_state_t *st)
{
    sg_control_init(st, QPC_FREQ, ESC_MS);
}

typedef struct {
    sg_control_state_t *st;
    size_t              trigger_index;
    int                 calls;
    bool                fired;
} preempt_hook_ctx_t;

static void preempt_after_step(size_t completed_index, void *user)
{
    preempt_hook_ctx_t *ctx = (preempt_hook_ctx_t *)user;
    if (!ctx) return;
    ctx->calls++;
    if (!ctx->fired && completed_index == ctx->trigger_index) {
        sg_on_human_input(ctx->st);
        ctx->fired = true;
    }
}

int main(void)
{
    sg_control_state_t st;
    demo_config_t cfg;
    demo_plan_t plan;
    demo_run_options_t opts;
    demo_result_t res;

    /* ================= A. defaults and deterministic plan ================= */
    demo_config_init(&cfg);
    demo_run_options_init(&opts);
    check(wcslen(cfg.title) > 0 && wcslen(cfg.body) > 0 &&
          cfg.max_age_ms == 2000 && cfg.base_intent_id == 100,
          "A1 config defaults populate title/body/timing/intent base");
    check(opts.dry_run && !opts.allow_live_input,
          "A2 run options default to dry-run with live input disabled");
    demo_config_init(NULL);
    demo_run_options_init(NULL);
    check(true, "A3 init functions tolerate NULL pointers");

    check(demo_build_notepad_plan(&cfg, &plan) &&
          plan.count == DEMO_NOTEPAD_STEP_COUNT,
          "A4 plan builds 3 deterministic Notepad steps");
    check(strcmp(plan.steps[0].name, "focus_editor") == 0 &&
          plan.steps[0].command.kind == ACT_CLICK_ABS &&
          plan.steps[0].command.x == cfg.click_x &&
          plan.steps[0].command.y == cfg.click_y &&
          plan.steps[0].command.button == ACT_BTN_LEFT &&
          plan.steps[0].command.click_count == 1,
          "A5 step 0 is a left click at configured editor point");
    check(strcmp(plan.steps[1].name, "type_title") == 0 &&
          plan.steps[1].command.kind == ACT_TYPE_UNICODE &&
          plan.steps[1].command.text == cfg.title,
          "A6 step 1 types title via ACT_TYPE_UNICODE");
    check(strcmp(plan.steps[2].name, "paste_body") == 0 &&
          plan.steps[2].command.kind == ACT_PASTE_TEXT &&
          plan.steps[2].command.text == cfg.body,
          "A7 step 2 pastes body via ACT_PASTE_TEXT");
    check(plan.steps[0].action == SG_ACT_GUI_INPUT &&
          plan.steps[0].scope == SG_SCOPE_APP &&
          plan.steps[1].action == SG_ACT_GUI_INPUT &&
          plan.steps[1].scope == SG_SCOPE_APP &&
          plan.steps[2].action == SG_ACT_GUI_INPUT &&
          plan.steps[2].scope == SG_SCOPE_APP,
          "A8 every step is bound to GUI_INPUT + APP scope");
    check(plan.steps[0].intent_id == 100 &&
          plan.steps[1].intent_id == 101 &&
          plan.steps[2].intent_id == 102,
          "A9 steps carry sequential intent ids");
    check(!plan.steps[0].from_untrusted_screen &&
          !plan.steps[1].from_untrusted_screen &&
          !plan.steps[2].from_untrusted_screen &&
          !plan.steps[0].user_confirmed &&
          !plan.steps[1].user_confirmed &&
          !plan.steps[2].user_confirmed,
          "A10 plan marks steps trusted and unconfirmed (no auto RED confirm)");

    {
        demo_config_t bad;
        demo_plan_t bad_plan;
        demo_config_init(&bad);
        bad.title[0] = L'\0';
        check(!demo_build_notepad_plan(&bad, &bad_plan) && bad_plan.count == 0,
              "A11 empty title rejected");
        demo_config_init(&bad);
        bad.body[0] = L'\0';
        check(!demo_build_notepad_plan(&bad, &bad_plan) && bad_plan.count == 0,
              "A12 empty body rejected");
        demo_config_init(&bad);
        bad.base_intent_id = 0;
        check(!demo_build_notepad_plan(&bad, &bad_plan) && bad_plan.count == 0,
              "A13 zero base intent id rejected");
        demo_config_init(&bad);
        memset(bad.title, L'x', sizeof(bad.title));
        check(!demo_build_notepad_plan(&bad, &bad_plan) && bad_plan.count == 0,
              "A14 unterminated title rejected");
        check(!demo_build_notepad_plan(NULL, &bad_plan) && bad_plan.count == 0,
              "A15 NULL config rejected");
        check(!demo_build_notepad_plan(&cfg, NULL),
              "A16 NULL output plan rejected");
    }

    /* ================= B. happy-path dry-run ================= */
    init_state(&st);
    demo_config_init(&cfg);
    demo_build_notepad_plan(&cfg, &plan);
    {
        POINT before, after;
        bool got_before = GetCursorPos(&before) != 0;

        demo_run_options_init(&opts);
        memset(&res, 0xAA, sizeof(res));
        check(demo_run_plan(&st, &plan, &opts, NOW_QPC, &res) == DEMO_OK &&
              res.status == DEMO_OK &&
              res.steps_completed == 3 && res.steps_attempted == 3 &&
              res.stopped_at == 3 && res.dry_run && res.actuator_called &&
              res.last_act_status == ACT_OK &&
              res.last_decision.verdict == SG_ALLOW &&
              res.last_decision.lane == SG_LANE_YELLOW &&
              res.last_decision.reason != NULL &&
              strcmp(res.last_decision.reason, "allowed") == 0,
              "B1 default plan runs all 3 steps dry-run with YELLOW allows");

        memset(&res, 0xAA, sizeof(res));
        check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_OK &&
              res.steps_completed == 3 && res.dry_run,
              "B2 NULL options fall back to fail-closed dry-run");

        memset(&res, 0xAA, sizeof(res));
        check(demo_run_notepad(&st, &cfg, NOW_QPC, &res) == DEMO_OK &&
              res.steps_completed == 3 && res.steps_attempted == 3 &&
              res.dry_run && res.last_act_status == ACT_OK,
              "B3 convenience demo_run_notepad completes dry-run");

        /* Even if dry_run is cleared, missing live ack forces dry-run. */
        demo_run_options_init(&opts);
        opts.dry_run = false;
        memset(&res, 0xAA, sizeof(res));
        check(demo_run_plan(&st, &plan, &opts, NOW_QPC, &res) == DEMO_OK &&
              res.steps_completed == 3 && res.dry_run,
              "B4 dry_run=false without allow_live_input still stays dry-run");

        if (got_before) {
            bool got_after = GetCursorPos(&after) != 0;
            check(got_after && before.x == after.x && before.y == after.y,
                  "B5 dry-run plan left the real cursor untouched");
        } else {
            check(true, "B5 cursor position unavailable on this session (skipped)");
        }
    }

    /* ================= C. authorization failures stop the plan ================= */
    init_state(&st);
    demo_config_init(&cfg);

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].target_path = L"C:\\Windows\\System32\\notepad.exe";
    memset(&res, 0, sizeof(res));
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_DENIED &&
          res.status == DEMO_STOPPED_DENIED &&
          res.steps_completed == 0 && res.steps_attempted == 1 &&
          res.stopped_at == 0 && !res.actuator_called &&
          res.last_act_status == ACT_ERR_DENIED &&
          res.last_decision.verdict == SG_DENY_PROTECTED &&
          res.last_decision.reason != NULL &&
          strcmp(res.last_decision.reason, "protected_path") == 0,
          "C1 protected target path denied before actuator, stops at step 0");

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].target_path = L"C:\\Users\\x\\*.txt";
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_DENIED &&
          res.steps_completed == 0 && res.steps_attempted == 1 &&
          res.last_decision.verdict == SG_DENY_WILDCARD,
          "C2 wildcard target path denied, stops at step 0");

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].from_untrusted_screen = true;
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_DENIED &&
          res.steps_completed == 0 && res.last_decision.verdict == SG_DENY_PROMPT_INJ,
          "C3 untrusted-screen request denied, stops at step 0");

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].action = SG_ACT_SYSTEM_ADMIN;
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_DENIED &&
          res.steps_completed == 0 &&
          res.last_decision.verdict == SG_DENY_UNCONFIRMED,
          "C4 unconfirmed RED action denied, stops at step 0");

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].scope = SG_SCOPE_FILE;
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_ACTUATOR_ERROR &&
          res.steps_completed == 0 && res.steps_attempted == 1 &&
          res.stopped_at == 0 && res.actuator_called &&
          res.last_act_status == ACT_ERR_BAD_INPUT &&
          res.last_decision.verdict == SG_DENY_BAD_INPUT,
          "C5 scope/action binding mismatch rejected by actuator");

    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[0].command.click_count = 0;
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_ACTUATOR_ERROR &&
          res.steps_completed == 0 && res.actuator_called &&
          res.last_act_status == ACT_ERR_BAD_INPUT,
          "C6 malformed click payload rejected in dry-run");

    /* Denial on a later step must stop without running remaining steps. */
    demo_build_notepad_plan(&cfg, &plan);
    plan.steps[1].target_path = L"C:\\Windows\\System32\\cmd.exe";
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_DENIED &&
          res.steps_completed == 1 && res.steps_attempted == 2 &&
          res.stopped_at == 1 && !res.actuator_called &&
          res.last_decision.verdict == SG_DENY_PROTECTED,
          "C7 mid-plan authorization denial stops before step 2");

    /* ================= D. preemption and kill-switch stop immediately ================= */
    init_state(&st);
    demo_config_init(&cfg);
    demo_build_notepad_plan(&cfg, &plan);
    sg_on_human_input(&st);
    memset(&res, 0, sizeof(res));
    check(demo_run_plan(&st, &plan, NULL, NOW_QPC, &res) == DEMO_STOPPED_PREEMPTED &&
          res.status == DEMO_STOPPED_PREEMPTED &&
          res.steps_completed == 0 && res.steps_attempted == 1 &&
          res.stopped_at == 0 && !res.actuator_called &&
          res.last_act_status == ACT_ERR_DENIED &&
          res.last_decision.verdict == SG_DENY_PREEMPTED &&
          res.last_decision.reason != NULL &&
          strcmp(res.last_decision.reason, "human_preempt") == 0,
          "D1 human preemption before plan stops at step 0 before actuator");

    init_state(&st);
    demo_build_notepad_plan(&cfg, &plan);
    {
        preempt_hook_ctx_t hook;
        memset(&hook, 0, sizeof(hook));
        hook.st = &st;
        hook.trigger_index = 0;
        demo_run_options_init(&opts);
        opts.on_step_complete = preempt_after_step;
        opts.hook_user = &hook;
        memset(&res, 0, sizeof(res));
        check(demo_run_plan(&st, &plan, &opts, NOW_QPC, &res) == DEMO_STOPPED_PREEMPTED &&
              res.steps_completed == 1 && res.steps_attempted == 2 &&
              res.stopped_at == 1 && !res.actuator_called &&
              res.last_act_status == ACT_ERR_DENIED &&
              res.last_decision.verdict == SG_DENY_PREEMPTED &&
              hook.calls == 1 && hook.fired && st.human_preempt != 0,
              "D2 mid-plan human preemption stops before next step runs");
    }

    init_state(&st);
    demo_build_notepad_plan(&cfg, &plan);
    {
        int64_t t0 = 8000LL * TICKS_PER_MS;
        bool first  = sg_on_escape_key(&st, t0);
        bool second = sg_on_escape_key(&st, t0 + 100LL * TICKS_PER_MS);
        memset(&res, 0, sizeof(res));
        check(!first && second &&
              demo_run_plan(&st, &plan, NULL, t0 + 100LL * TICKS_PER_MS, &res) ==
                  DEMO_STOPPED_KILLSWITCH &&
              res.steps_completed == 0 && res.steps_attempted == 1 &&
              res.stopped_at == 0 && !res.actuator_called &&
              res.last_act_status == ACT_ERR_DENIED &&
              res.last_decision.verdict == SG_DENY_KILLSWITCH &&
              res.last_decision.reason != NULL &&
              strcmp(res.last_decision.reason, "killswitch_active") == 0,
              "D3 double-Escape kill-switch stops plan before step 0");
    }

    /* ================= E. bad arguments fail closed ================= */
    init_state(&st);
    demo_config_init(&cfg);
    demo_build_notepad_plan(&cfg, &plan);

    memset(&res, 0xAA, sizeof(res));
    check(demo_run_plan(NULL, &plan, NULL, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT &&
          res.status == DEMO_ERR_BAD_INPUT &&
          res.last_decision.verdict == SG_DENY_BAD_INPUT,
          "E1 NULL control state returns bad input with deny result");
    check(demo_run_plan(&st, NULL, NULL, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT &&
          res.status == DEMO_ERR_BAD_INPUT,
          "E2 NULL plan returns bad input");
    {
        demo_plan_t empty_plan;
        memset(&empty_plan, 0, sizeof(empty_plan));
        check(demo_run_plan(&st, &empty_plan, NULL, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT,
              "E3 empty plan returns bad input");
        empty_plan.count = DEMO_PLAN_MAX_STEPS + 1u;
        check(demo_run_plan(&st, &empty_plan, NULL, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT,
              "E4 oversized plan count returns bad input");
    }
    check(demo_run_notepad(NULL, &cfg, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT &&
          res.status == DEMO_ERR_BAD_INPUT,
          "E5 convenience wrapper rejects NULL control state");
    check(demo_run_notepad(&st, NULL, NOW_QPC, &res) == DEMO_ERR_BAD_INPUT &&
          res.status == DEMO_ERR_BAD_INPUT,
          "E6 convenience wrapper rejects NULL config");
    check(demo_run_notepad(&st, &cfg, NOW_QPC, NULL) == DEMO_OK,
          "E7 NULL result output is optional");

    /* ================= F. memory budget ================= */
    {
        size_t rss = sg_get_process_ram_bytes();
        printf("RSS bytes: %zu (limit %llu)\n", rss,
               (unsigned long long)SKYDIVE_MAX_RAM_BYTES);
        check(rss > 0 && (uint64_t)rss <= SKYDIVE_MAX_RAM_BYTES,
              "F1 process working set within 100 MB budget");
    }

    printf("\n%d/%d passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}
