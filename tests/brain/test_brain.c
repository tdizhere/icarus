/*
 * test_brain.c - deterministic suite for the TKT-033 bounded recovery
 * controller. Pure C11, fixed-size stack storage, zero heap.
 */
#include <stdint.h>
#include <stdio.h>

#include "brain.h"

static int g_total = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) ++g_failed;
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
}

/* ------------------------------------------------------------------------- */
/* 1. Initialization and basic start                                         */
/* ------------------------------------------------------------------------- */
static void test_01_init_start(void)
{
    printf("\n== Group 1: init + start ==\n");
    br_controller_t c;
    br_init(&c);

    check(c.state == BR_STATE_IDLE &&
          c.path == BR_PATH_PRIMARY &&
          c.attempts == 0u &&
          c.reason == BR_REASON_NONE &&
          c.step_started_tick == 0u &&
          c.last_tick == 0u &&
          !c.tick_seen,
          "1.1 init -> idle, primary, zero attempts, no tick baseline");

    br_init(NULL);
    br_reset(NULL);
    check(true, "1.2 init(NULL)/reset(NULL) do not crash");

    br_decision_t d = br_start(&c, 1000u);
    check(d == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE &&
          c.path == BR_PATH_PRIMARY &&
          c.attempts == 1u &&
          c.reason == BR_REASON_NONE &&
          c.step_started_tick == 1000u &&
          c.last_tick == 1000u &&
          c.tick_seen,
          "1.3 start -> active, primary, attempt 1, tick baseline");

    br_controller_t z;
    br_init(&z);
    check(br_start(&z, 0u) == BR_DECISION_CONTINUE &&
          z.state == BR_STATE_ACTIVE &&
          z.attempts == 1u &&
          z.step_started_tick == 0u,
          "1.4 tick 0 is a valid monotonic start tick");
}

/* ------------------------------------------------------------------------- */
/* 2. Happy path and success                                                 */
/* ------------------------------------------------------------------------- */
static void test_02_success(void)
{
    printf("\n== Group 2: success path ==\n");
    br_controller_t c;
    br_init(&c);

    check(br_start(&c, 1000u) == BR_DECISION_CONTINUE,
          "2.1 start at 1000");
    check(br_tick(&c, 1000u) == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE,
          "2.2 same-tick tick stays active");
    check(br_tick(&c, 15999u) == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE,
          "2.3 14999 ticks elapsed still active");

    br_decision_t d = br_report(&c, 15999u, BR_OUTCOME_SUCCESS);
    check(d == BR_DECISION_COMPLETE &&
          c.state == BR_STATE_IDLE &&
          c.reason == BR_REASON_SUCCESS &&
          c.attempts == 1u,
          "2.4 success at 14999 -> complete, idle, success reason");

    check(br_tick(&c, 16000u) == BR_DECISION_IDLE &&
          c.state == BR_STATE_IDLE,
          "2.5 tick while idle returns idle");

    check(br_start(&c, 16000u) == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE &&
          c.path == BR_PATH_PRIMARY &&
          c.attempts == 1u &&
          c.step_started_tick == 16000u &&
          c.reason == BR_REASON_NONE,
          "2.6 new step after success needs no reset");

    check(br_report(&c, 16001u, BR_OUTCOME_SUCCESS) == BR_DECISION_COMPLETE &&
          c.state == BR_STATE_IDLE,
          "2.7 second step completes cleanly");
}

/* ------------------------------------------------------------------------- */
/* 3. Three-attempt bound and alternate path                                 */
/* ------------------------------------------------------------------------- */
static void test_03_retry_bound(void)
{
    printf("\n== Group 3: max 3 attempts + alternate path ==\n");
    br_controller_t c;
    br_init(&c);

    check(br_start(&c, 10000u) == BR_DECISION_CONTINUE,
          "3.1 start attempt 1 on primary");
    br_decision_t d = br_report(&c, 11000u, BR_OUTCOME_FAILED);
    check(d == BR_DECISION_RETRY &&
          c.state == BR_STATE_ACTIVE &&
          c.attempts == 2u &&
          c.path == BR_PATH_ALTERNATE &&
          c.reason == BR_REASON_RETRY,
          "3.2 failure 1 -> retry attempt 2 on alternate path");

    d = br_report(&c, 12000u, BR_OUTCOME_FAILED);
    check(d == BR_DECISION_RETRY &&
          c.state == BR_STATE_ACTIVE &&
          c.attempts == 3u &&
          c.path == BR_PATH_ALTERNATE,
          "3.3 failure 2 -> retry attempt 3 on alternate path");

    d = br_report(&c, 13000u, BR_OUTCOME_FAILED);
    check(d == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.attempts == 3u &&
          c.reason == BR_REASON_ATTEMPTS_EXHAUSTED,
          "3.4 failure 3 -> GUIDE, attempts exhausted");

    check(br_report(&c, 14000u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_ATTEMPTS_EXHAUSTED,
          "3.5 success after GUIDE cannot clear lockout");

    check(br_tick(&c, 15000u) == BR_DECISION_GUIDE &&
          br_start(&c, 15000u) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE,
          "3.6 tick/start while in GUIDE stay locked");

    br_reset(&c);
    check(c.state == BR_STATE_IDLE &&
          c.attempts == 0u &&
          c.path == BR_PATH_PRIMARY &&
          c.reason == BR_REASON_NONE &&
          c.step_started_tick == 0u &&
          c.tick_seen && c.last_tick == 15000u,
          "3.7 reset clears step/guide state, preserves tick baseline");

    check(br_start(&c, 15000u) == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE &&
          c.attempts == 1u &&
          c.path == BR_PATH_PRIMARY,
          "3.8 start after reset uses fresh primary attempt 1");

    /* Third attempt may still succeed. */
    br_controller_t s;
    br_init(&s);
    (void)br_start(&s, 20000u);
    (void)br_report(&s, 20100u, BR_OUTCOME_FAILED);
    (void)br_report(&s, 20200u, BR_OUTCOME_FAILED);
    check(s.attempts == 3u && s.path == BR_PATH_ALTERNATE,
          "3.9 third attempt active on alternate path");
    d = br_report(&s, 20300u, BR_OUTCOME_SUCCESS);
    check(d == BR_DECISION_COMPLETE &&
          s.state == BR_STATE_IDLE &&
          s.reason == BR_REASON_SUCCESS &&
          s.attempts == 3u,
          "3.10 third attempt success -> complete, no GUIDE");
}

/* ------------------------------------------------------------------------- */
/* 4. Timeout boundary and monotonic overflow safety                         */
/* ------------------------------------------------------------------------- */
static void test_04_timeout(void)
{
    printf("\n== Group 4: 15 s timeout boundary ==\n");
    br_controller_t c;
    br_init(&c);

    (void)br_start(&c, 100000u);
    check(br_tick(&c, 114999u) == BR_DECISION_CONTINUE &&
          c.state == BR_STATE_ACTIVE,
          "4.1 elapsed 14999 -> still active");
    check(br_tick(&c, 115000u) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_TIMEOUT,
          "4.2 elapsed 15000 -> GUIDE timeout");

    br_reset(&c);
    (void)br_start(&c, 200000u);
    (void)br_report(&c, 210000u, BR_OUTCOME_FAILED);
    check(br_tick(&c, 214999u) == BR_DECISION_CONTINUE &&
          c.attempts == 2u,
          "4.3 retry still active before deadline");
    check(br_tick(&c, 215000u) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_TIMEOUT &&
          c.attempts == 2u,
          "4.4 timeout on attempt 2 -> GUIDE timeout, not exhausted");

    br_reset(&c);
    (void)br_start(&c, 300000u);
    check(br_report(&c, 315000u, BR_OUTCOME_FAILED) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_TIMEOUT,
          "4.5 report failure at deadline -> timeout");

    br_reset(&c);
    (void)br_start(&c, 400000u);
    check(br_report(&c, 415000u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_TIMEOUT,
          "4.6 report success at deadline -> timeout (fail-closed)");

    br_reset(&c);
    (void)br_start(&c, 500000u);
    check(br_report(&c, 515000u, BR_OUTCOME_UNCERTAIN) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_TIMEOUT,
          "4.7 deadline takes precedence over uncertainty");

    br_reset(&c);
    (void)br_start(&c, 600000u);
    check(br_report(&c, 614999u, BR_OUTCOME_SUCCESS) == BR_DECISION_COMPLETE &&
          c.state == BR_STATE_IDLE,
          "4.8 success at 14999 -> complete");

    /* Deadline arithmetic must not overflow near UINT64_MAX. */
    br_controller_t hi;
    br_init(&hi);
    check(br_start(&hi, UINT64_MAX - 14999u) == BR_DECISION_CONTINUE &&
          br_tick(&hi, UINT64_MAX) == BR_DECISION_CONTINUE &&
          hi.state == BR_STATE_ACTIVE,
          "4.9 near-max tick: elapsed 14999 still active");

    br_init(&hi);
    check(br_start(&hi, UINT64_MAX - 15000u) == BR_DECISION_CONTINUE &&
          br_tick(&hi, UINT64_MAX) == BR_DECISION_GUIDE &&
          hi.reason == BR_REASON_TIMEOUT,
          "4.10 near-max tick: elapsed 15000 -> timeout, no overflow");

    br_init(&hi);
    (void)br_start(&hi, UINT64_MAX - 15000u);
    check(br_report(&hi, UINT64_MAX, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          hi.reason == BR_REASON_TIMEOUT,
          "4.11 near-max tick report at deadline -> timeout");
}

/* ------------------------------------------------------------------------- */
/* 5. Uncertainty immediately pauses in GUIDE                                */
/* ------------------------------------------------------------------------- */
static void test_05_uncertainty(void)
{
    printf("\n== Group 5: uncertainty pauses GUIDE ==\n");
    br_controller_t c;
    br_init(&c);

    (void)br_start(&c, 500000u);
    check(br_tick(&c, 500100u) == BR_DECISION_CONTINUE,
          "5.1 active before uncertainty");
    check(br_report(&c, 500100u, BR_OUTCOME_UNCERTAIN) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_UNCERTAIN &&
          c.attempts == 1u,
          "5.2 uncertain outcome -> immediate GUIDE");

    check(br_tick(&c, 500200u) == BR_DECISION_GUIDE &&
          br_report(&c, 500300u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          br_start(&c, 500400u) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_UNCERTAIN,
          "5.3 GUIDE is sticky until explicit reset");

    br_reset(&c);
    check(c.state == BR_STATE_IDLE &&
          br_start(&c, 500500u) == BR_DECISION_CONTINUE &&
          c.attempts == 1u,
          "5.4 reset leaves GUIDE and allows fresh start");

    br_controller_t u;
    br_init(&u);
    (void)br_start(&u, 600000u);
    (void)br_report(&u, 601000u, BR_OUTCOME_FAILED);
    check(br_report(&u, 602000u, BR_OUTCOME_UNCERTAIN) == BR_DECISION_GUIDE &&
          u.reason == BR_REASON_UNCERTAIN &&
          u.attempts == 2u,
          "5.5 uncertainty after one retry still goes straight to GUIDE");
}

/* ------------------------------------------------------------------------- */
/* 6. Monotonic tick enforcement                                             */
/* ------------------------------------------------------------------------- */
static void test_06_monotonic(void)
{
    printf("\n== Group 6: monotonic ticks ==\n");
    br_controller_t c;
    br_init(&c);

    (void)br_start(&c, 1000u);
    check(br_tick(&c, 999u) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_NON_MONOTONIC,
          "6.1 backwards tick while active -> GUIDE non-monotonic");

    check(br_report(&c, 1001u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_NON_MONOTONIC,
          "6.2 GUIDE reason preserved after later report");

    br_reset(&c);
    check(br_start(&c, 999u) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_NON_MONOTONIC,
          "6.3 reset preserves tick baseline; backwards start rejected");

    br_reset(&c);
    check(br_start(&c, 1001u) == BR_DECISION_CONTINUE,
          "6.4 reset + equal tick starts cleanly");

    check(br_report(&c, 999u, BR_OUTCOME_FAILED) == BR_DECISION_GUIDE &&
          c.reason == BR_REASON_NON_MONOTONIC,
          "6.5 backwards tick in report -> GUIDE non-monotonic");

    br_controller_t i;
    br_init(&i);
    check(br_tick(&i, 1000u) == BR_DECISION_IDLE &&
          i.tick_seen && i.last_tick == 1000u,
          "6.6 tick while idle establishes baseline");
    check(br_tick(&i, 999u) == BR_DECISION_GUIDE &&
          i.reason == BR_REASON_NON_MONOTONIC,
          "6.7 backwards tick while idle -> GUIDE non-monotonic");

    br_init(&i);
    check(br_start(&i, 0u) == BR_DECISION_CONTINUE &&
          i.state == BR_STATE_ACTIVE,
          "6.8 init clears tick baseline for fresh controller");
}

/* ------------------------------------------------------------------------- */
/* 7. Invalid calls fail closed                                              */
/* ------------------------------------------------------------------------- */
static void test_07_bad_input(void)
{
    printf("\n== Group 7: invalid calls fail closed ==\n");
    check(br_start(NULL, 1u) == BR_DECISION_GUIDE &&
          br_tick(NULL, 1u) == BR_DECISION_GUIDE &&
          br_report(NULL, 1u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE,
          "7.1 NULL controller returns GUIDE");

    br_controller_t c;
    br_init(&c);
    check(br_report(&c, 100u, BR_OUTCOME_SUCCESS) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_BAD_INPUT,
          "7.2 report while idle -> GUIDE bad input");

    br_init(&c);
    check(br_report(&c, 100u, (br_outcome_t)99) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_BAD_INPUT,
          "7.3 invalid outcome enum -> GUIDE bad input");

    br_init(&c);
    (void)br_start(&c, 100u);
    check(br_start(&c, 101u) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_BAD_INPUT &&
          c.attempts == 1u,
          "7.4 double start while active -> GUIDE bad input");

    br_init(&c);
    (void)br_start(&c, 100u);
    check(br_report(&c, 101u, (br_outcome_t)-1) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_BAD_INPUT,
          "7.5 invalid outcome while active -> GUIDE bad input");

    br_init(&c);
    (void)br_start(&c, 100u);
    (void)br_report(&c, 101u, BR_OUTCOME_UNCERTAIN);
    check(br_report(&c, 102u, (br_outcome_t)99) == BR_DECISION_GUIDE &&
          c.state == BR_STATE_GUIDE &&
          c.reason == BR_REASON_UNCERTAIN,
          "7.6 invalid outcome in GUIDE preserves original GUIDE reason");
}

int main(void)
{
    printf("=== TKT-033 bounded recovery controller test suite ===\n");
    test_01_init_start();
    test_02_success();
    test_03_retry_bound();
    test_04_timeout();
    test_05_uncertainty();
    test_06_monotonic();
    test_07_bad_input();
    check(br_route(SG_ACT_GUI_INPUT, 80u, true) == BR_ROUTE_EXECUTE,
          "8.1 confident fresh GUI suggests execution");
    check(br_route(SG_ACT_GUI_INPUT, 79u, true) == BR_ROUTE_GUIDE,
          "8.2 uncertain GUI suggests guidance");
    check(br_route(SG_ACT_OUTBOUND_SEND, 100u, true) == BR_ROUTE_CONFIRM,
          "8.3 confidence cannot bypass confirmation");
    check(br_route(SG_ACT_GUI_INPUT, 100u, false) == BR_ROUTE_GUIDE,
          "8.4 stale observation requires guidance");
    check(br_route((sg_action_t)999, 100u, true) == BR_ROUTE_DENY &&
          br_route(SG_ACT_READ_ONLY, 101u, true) == BR_ROUTE_DENY,
          "8.5 invalid inputs denied");

    printf("\n=== SUMMARY: %d/%d [PASS], %d [FAIL] ===\n",
           g_total - g_failed, g_total, g_failed);
    return g_failed == 0 ? 0 : 1;
}
