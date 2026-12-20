/*
 * test_world.c - deterministic tests for brain/world.h / world.c (TKT-032).
 * Pure C11, zero external framework, zero heap.
 */
#include <stdio.h>
#include <string.h>

#include "world.h"

static int g_total  = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) {
        ++g_failed;
    }
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
}

static world_observation_t obs(uint64_t seq, world_obs_state_t state)
{
    world_observation_t o;
    o.frame_seq = seq;
    o.state = state;
    return o;
}

static world_decision_t run(world_state_t *st,
                            uint64_t seq,
                            world_obs_state_t state)
{
    world_observation_t o = obs(seq, state);
    return world_validate(st, &o);
}

int main(void)
{
    world_state_t st;
    world_decision_t d;
    world_decision_t d2;
    uint64_t i;

    _Static_assert(sizeof(world_state_t) <= 128u,
                   "world_state_t must stay bounded");

    /* ================= A. initialization & observation names ============ */
    world_init(&st);
    check(st.frame_count == 0u && !st.initialized && !st.stop_hunting &&
          !st.guide_paused && !st.captcha_latched &&
          !st.login_flow_active,
          "A1 world_init clears bounded state and latches");

    check(world_obs_state_valid(WORLD_OBS_TARGET_PRESENT) &&
          world_obs_state_valid(WORLD_OBS_TARGET_MISSING) &&
          world_obs_state_valid(WORLD_OBS_SHIFTED) &&
          world_obs_state_valid(WORLD_OBS_LOGIN_EXPIRED) &&
          world_obs_state_valid(WORLD_OBS_CAPTCHA) &&
          world_obs_state_valid(WORLD_OBS_UNCERTAIN),
          "A2 all six explicit observed states are valid");

    check(!world_obs_state_valid((world_obs_state_t)99),
          "A3 invalid observed state rejected");

    check(strcmp(world_obs_name(WORLD_OBS_TARGET_PRESENT),
                 "TARGET_PRESENT") == 0 &&
          strcmp(world_obs_name(WORLD_OBS_TARGET_MISSING),
                 "TARGET_MISSING") == 0 &&
          strcmp(world_obs_name(WORLD_OBS_SHIFTED), "SHIFTED") == 0 &&
          strcmp(world_obs_name(WORLD_OBS_LOGIN_EXPIRED),
                 "LOGIN_EXPIRED") == 0 &&
          strcmp(world_obs_name(WORLD_OBS_CAPTCHA), "CAPTCHA") == 0 &&
          strcmp(world_obs_name(WORLD_OBS_UNCERTAIN), "UNCERTAIN") == 0,
          "A4 observation state names are stable");

    check(strcmp(world_action_name(WORLD_ACTION_CONTINUE), "CONTINUE") == 0 &&
          strcmp(world_action_name(WORLD_ACTION_LOGIN_FLOW),
                 "LOGIN_FLOW") == 0 &&
          strcmp(world_action_name(WORLD_ACTION_STOP_HUNTING),
                 "STOP_HUNTING") == 0 &&
          strcmp(world_action_name(WORLD_ACTION_GUIDE_PAUSE),
                 "GUIDE_PAUSE") == 0,
          "A5 action names are stable");

    /* ================= B. present -> missing stops hunting =============== */
    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          d.reason == WORLD_REASON_TARGET_PRESENT &&
          d.target_present && !d.human_required &&
          !d.has_previous_state && !d.state_changed &&
          d.automation_allowed && world_automation_allowed(&d),
          "B1 frame 1 target present continues automation");

    for (i = 2u; i <= 9u; ++i) {
        d = run(&st, i, WORLD_OBS_TARGET_PRESENT);
    }
    check(d.action == WORLD_ACTION_CONTINUE &&
          d.frame_seq == 9u && d.frame_count == 9u &&
          st.missing_count == 0u,
          "B2 frames 2..9 present stay stable");

    d = run(&st, 10u, WORLD_OBS_TARGET_MISSING);
    check(d.action == WORLD_ACTION_STOP_HUNTING &&
          d.reason == WORLD_REASON_TARGET_MISSING &&
          d.stop_hunting && !d.target_present &&
          !d.automation_allowed && !world_automation_allowed(&d) &&
          d.frame_seq == 10u && d.frame_count == 10u &&
          d.has_previous_state && d.state_changed &&
          st.stop_hunting && st.missing_count == 1u,
          "B3 frame-1 file gone at frame-10 stops hunting");

    d = run(&st, 11u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_STOP_HUNTING &&
          d.stop_hunting && !d.automation_allowed &&
          st.frame_count == 11u,
          "B4 stop-hunting latch prevents re-hunt on later present");

    world_reset(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          !st.stop_hunting && st.frame_count == 1u,
          "B5 reset clears stop-hunting latch for new task");

    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_MISSING);
    check(d.action == WORLD_ACTION_STOP_HUNTING &&
          d.stop_hunting && !d.has_previous_state,
          "B6 missing on first observation also stops hunting");

    /* ================= C. shifted UI resyncs ============================ */
    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE, "C1 baseline present accepted");

    d = run(&st, 2u, WORLD_OBS_SHIFTED);
    check(d.action == WORLD_ACTION_RESYNC &&
          d.reason == WORLD_REASON_UI_SHIFTED &&
          d.target_present && !d.stop_hunting &&
          !d.human_required && !d.automation_allowed &&
          d.state_changed && st.shift_count == 1u,
          "C2 shifted UI routes to RESYNC without stopping hunt");

    d = run(&st, 3u, WORLD_OBS_SHIFTED);
    check(d.action == WORLD_ACTION_RESYNC && st.shift_count == 2u,
          "C3 repeated shifted UI keeps resyncing");

    d = run(&st, 4u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          d.state_changed && d.uncertain_streak == 0u,
          "C4 present after shift returns to CONTINUE");

    /* ================= D. expired login routes to re-login ============== */
    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE, "D1 baseline present accepted");

    d = run(&st, 2u, WORLD_OBS_LOGIN_EXPIRED);
    check(d.action == WORLD_ACTION_LOGIN_FLOW &&
          d.reason == WORLD_REASON_LOGIN_EXPIRED &&
          d.login_expired && !d.captcha_detected &&
          !d.human_required && !d.automation_allowed &&
          st.login_flow_active &&
          st.login_expired_count == 1u,
          "D2 expired login routes immediately to LOGIN_FLOW");

    d = run(&st, 3u, WORLD_OBS_LOGIN_EXPIRED);
    check(d.action == WORLD_ACTION_LOGIN_FLOW &&
          st.login_expired_count == 2u,
          "D3 repeated expired login stays on LOGIN_FLOW");

    d = run(&st, 4u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          !d.login_expired && !st.login_flow_active,
          "D4 present after re-login clears login flow state");

    /* ================= E. CAPTCHA always pauses in GUIDE ================ */
    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE, "E1 baseline present accepted");

    d = run(&st, 2u, WORLD_OBS_CAPTCHA);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.reason == WORLD_REASON_CAPTCHA_REQUIRES_HUMAN &&
          d.human_required && d.captcha_detected &&
          !d.automation_allowed && !world_automation_allowed(&d) &&
          st.guide_paused && st.captcha_latched &&
          st.captcha_count == 1u,
          "E2 CAPTCHA pauses in GUIDE and forbids automation");

    d = run(&st, 3u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.human_required && d.captcha_detected &&
          !d.automation_allowed && !world_automation_allowed(&d) &&
          d.observed == WORLD_OBS_TARGET_PRESENT,
          "E3 CAPTCHA latch never auto-resumes on later present");

    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_LOGIN_EXPIRED);
    check(d.action == WORLD_ACTION_LOGIN_FLOW,
          "E4 login-expired baseline routes to LOGIN_FLOW");

    d = run(&st, 2u, WORLD_OBS_CAPTCHA);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.reason == WORLD_REASON_CAPTCHA_REQUIRES_HUMAN &&
          d.captcha_detected && d.human_required &&
          !d.automation_allowed,
          "E5 CAPTCHA precedence overrides login flow");

    world_reset(&st);
    d = run(&st, 1u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          !st.captcha_latched && !st.guide_paused,
          "E6 reset clears CAPTCHA GUIDE latch");

    /* ================= F. uncertain is bounded ========================== */
    world_init(&st);
    d = run(&st, 1u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_OBSERVE_MORE &&
          d.reason == WORLD_REASON_UNCERTAIN_RETRY &&
          d.uncertain_streak == 1u &&
          !d.human_required && !d.automation_allowed,
          "F1 first uncertain requests bounded re-observation");

    d = run(&st, 2u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_OBSERVE_MORE &&
          d.uncertain_streak == 2u,
          "F2 second uncertain still observes more");

    d = run(&st, 3u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE &&
          d.uncertain_streak == 0u,
          "F3 conclusive present resets uncertainty streak");

    d = run(&st, 4u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_OBSERVE_MORE &&
          d.uncertain_streak == 1u,
          "F4 uncertainty streak restarts after recovery");

    d = run(&st, 5u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_OBSERVE_MORE &&
          d.uncertain_streak == 2u,
          "F5 second uncertain in new streak observes more");

    d = run(&st, 6u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.reason == WORLD_REASON_UNCERTAIN_EXHAUSTED &&
          d.human_required &&
          !d.automation_allowed && !world_automation_allowed(&d) &&
          d.uncertain_streak == WORLD_MAX_UNCERTAIN_STREAK &&
          st.guide_paused,
          "F6 third uncertain exhausts bound and pauses in GUIDE");

    d = run(&st, 7u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.human_required && !d.automation_allowed,
          "F7 GUIDE pause latch holds until human reset");

    world_reset(&st);
    d = run(&st, 1u, WORLD_OBS_UNCERTAIN);
    check(d.action == WORLD_ACTION_OBSERVE_MORE &&
          d.uncertain_streak == 1u,
          "F8 reset clears GUIDE pause latch");

    /* ================= G. stale/out-of-order frames ignored ============= */
    world_init(&st);
    d = run(&st, 5u, WORLD_OBS_TARGET_PRESENT);
    check(d.action == WORLD_ACTION_CONTINUE && st.frame_count == 1u,
          "G1 frame 5 accepted as first observation");

    d = run(&st, 5u, WORLD_OBS_TARGET_MISSING);
    check(d.action == WORLD_ACTION_IGNORE_STALE &&
          d.reason == WORLD_REASON_STALE_FRAME && d.stale &&
          !d.automation_allowed && !st.stop_hunting &&
          st.frame_count == 1u && st.last_frame_seq == 5u,
          "G2 duplicate frame ignored without mutating stop state");

    d = run(&st, 4u, WORLD_OBS_TARGET_MISSING);
    check(d.action == WORLD_ACTION_IGNORE_STALE &&
          !st.stop_hunting && st.frame_count == 1u,
          "G3 out-of-order older frame ignored without mutation");

    d = run(&st, 6u, WORLD_OBS_TARGET_MISSING);
    check(d.action == WORLD_ACTION_STOP_HUNTING &&
          st.stop_hunting && st.frame_count == 2u,
          "G4 next monotonic frame is processed normally");

    /* ================= H. fail-closed bad input ========================= */
    world_init(&st);
    d = world_validate(NULL, NULL);
    check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
          d.reason == WORLD_REASON_BAD_INPUT &&
          d.human_required && !d.automation_allowed &&
          !world_automation_allowed(&d),
          "H1 NULL state/observation fails closed to GUIDE pause");

    {
        world_observation_t bad = obs(1u, (world_obs_state_t)77);
        d = world_validate(&st, &bad);
        check(d.action == WORLD_ACTION_GUIDE_PAUSE &&
              d.reason == WORLD_REASON_BAD_INPUT &&
              d.human_required && st.frame_count == 0u &&
              !st.initialized,
              "H2 invalid observed state fails closed without mutation");
    }

    {
        world_observation_t first = obs(0u, WORLD_OBS_TARGET_PRESENT);
        d = world_validate(&st, &first);
        check(d.action == WORLD_ACTION_CONTINUE &&
              d.frame_seq == 0u && st.frame_count == 1u,
              "H3 frame_seq 0 accepted as first monotonic frame");
    }

    world_init(NULL);
    world_reset(NULL);
    check(!world_automation_allowed(NULL),
          "H4 NULL helpers are safe");

    /* ================= I. determinism & independent replay ============== */
    {
        world_state_t a, b;
        const world_obs_state_t script[] = {
            WORLD_OBS_TARGET_PRESENT,
            WORLD_OBS_SHIFTED,
            WORLD_OBS_UNCERTAIN,
            WORLD_OBS_LOGIN_EXPIRED,
            WORLD_OBS_TARGET_PRESENT,
            WORLD_OBS_UNCERTAIN,
            WORLD_OBS_UNCERTAIN,
            WORLD_OBS_UNCERTAIN
        };
        bool same = true;
        world_init(&a);
        world_init(&b);
        for (i = 0u; i < (uint64_t)(sizeof(script) / sizeof(script[0])); ++i) {
            d  = run(&a, i + 1u, script[i]);
            d2 = run(&b, i + 1u, script[i]);
            if (d.action != d2.action || d.reason != d2.reason ||
                d.frame_seq != d2.frame_seq ||
                d.uncertain_streak != d2.uncertain_streak ||
                d.automation_allowed != d2.automation_allowed ||
                memcmp(&a, &b, sizeof(a)) != 0) {
                same = false;
            }
        }
        check(same &&
              d.action == WORLD_ACTION_GUIDE_PAUSE &&
              d.reason == WORLD_REASON_UNCERTAIN_EXHAUSTED,
              "I1 identical replay yields identical decisions and state");
    }

    printf("WORLD_TEST summary: %d total, %d passed, %d failed\n",
           g_total, g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
