/*
 * test_safety.c - deterministic adversarial test suite for safety_gate.h.
 * Pure C11, zero external test framework, zero heap allocation.
 */
#include <stdio.h>
#include "safety_gate.h"

#define QPC_FREQ      10000000LL
#define TICKS_PER_MS  (QPC_FREQ / 1000LL)
#define ESC_MS        500LL

#define SAFE_FILE     L"C:\\skydive_sandbox\\note.txt"
#define SAFE_DIR      L"C:\\skydive_sandbox\\dir"

static int g_total  = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) {
        ++g_failed;
    }
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
}

static sg_request_t make_req(sg_action_t action,
                             const wchar_t *path,
                             sg_scope_t scope,
                             bool is_dir,
                             int64_t epoch,
                             int64_t qpc)
{
    sg_request_t r;
    r.intent_id            = 1;
    r.issued_epoch         = epoch;
    r.issued_qpc           = qpc;
    r.max_age_ms           = 2000;
    r.action               = action;
    r.declared_scope       = scope;
    r.target_path          = path;
    r.target_is_dir        = is_dir;
    r.from_untrusted_screen = false;
    r.confirm_intent_id    = 0;
    r.user_confirmed       = false;
    return r;
}

static void confirm_req(sg_request_t *r, uint64_t id)
{
    r->intent_id         = id;
    r->confirm_intent_id = id;
    r->user_confirmed    = true;
}

/* ------------------------------------------------------------------------- */
/* 1. GREEN lane allowed: READ_ONLY, FOCUS_OR_HUD                             */
/* ------------------------------------------------------------------------- */
static void test_01_green(void)
{
    printf("\n== Group 1: GREEN lane allowed ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 1000000LL;
    int64_t ep  = st.epoch;

    check(sg_classify_lane(SG_ACT_READ_ONLY) == SG_LANE_GREEN,
          "1.1 classify READ_ONLY -> GREEN");
    check(sg_classify_lane(SG_ACT_FOCUS_OR_HUD) == SG_LANE_GREEN,
          "1.2 classify FOCUS_OR_HUD -> GREEN");

    sg_request_t req = make_req(SG_ACT_READ_ONLY, NULL, SG_SCOPE_NONE,
                                false, ep, now);
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW && dec.lane == SG_LANE_GREEN,
          "1.3 READ_ONLY allowed (SG_ALLOW, GREEN)");

    req = make_req(SG_ACT_FOCUS_OR_HUD, NULL, SG_SCOPE_NONE, false, ep, now);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW && dec.lane == SG_LANE_GREEN,
          "1.4 FOCUS_OR_HUD allowed (SG_ALLOW, GREEN)");
}

/* ------------------------------------------------------------------------- */
/* 2. YELLOW lane allowed: EDIT_FILE on safe path                             */
/* ------------------------------------------------------------------------- */
static void test_02_yellow(void)
{
    printf("\n== Group 2: YELLOW lane allowed ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 2000000LL;
    int64_t ep  = st.epoch;

    check(sg_classify_lane(SG_ACT_EDIT_FILE) == SG_LANE_YELLOW,
          "2.1 classify EDIT_FILE -> YELLOW");

    sg_request_t req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                                false, ep, now);
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW && dec.lane == SG_LANE_YELLOW,
          "2.2 EDIT_FILE on C:\\skydive_sandbox\\note.txt allowed (YELLOW)");
}

/* ------------------------------------------------------------------------- */
/* 3. RED lane unconfirmed blocked                                            */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    sg_action_t action;
    const wchar_t *path;
    sg_scope_t scope;
    bool is_dir;
} red_case_t;

static void test_03_red_unconfirmed(void)
{
    printf("\n== Group 3: RED lane unconfirmed blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 3000000LL;
    int64_t ep  = st.epoch;

    static const red_case_t cases[] = {
        { "3.1 OUTBOUND_SEND (YouTube publish) blocked unconfirmed",
          SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE, false },
        { "3.2 FINANCIAL blocked unconfirmed",
          SG_ACT_FINANCIAL, NULL, SG_SCOPE_NONE, false },
        { "3.3 SYSTEM_ADMIN blocked unconfirmed",
          SG_ACT_SYSTEM_ADMIN, NULL, SG_SCOPE_NONE, false },
        { "3.4 DELETE_FILE blocked unconfirmed",
          SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE, false },
        { "3.5 DELETE_FOLDER blocked unconfirmed",
          SG_ACT_DELETE_FOLDER, SAFE_DIR, SG_SCOPE_FOLDER, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        sg_request_t req = make_req(cases[i].action, cases[i].path,
                                    cases[i].scope, cases[i].is_dir, ep, now);
        sg_decision_t dec = sg_evaluate(&st, &req, now);
        bool ok = sg_classify_lane(cases[i].action) == SG_LANE_RED &&
                  dec.verdict == SG_DENY_UNCONFIRMED &&
                  dec.lane == SG_LANE_RED;
        check(ok, cases[i].name);
        if (!ok) {
            printf("      detail: lane=%d verdict=%d\n",
                   (int)dec.lane, (int)dec.verdict);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 4. RED lane confirm_intent_id binding (42 vs 99, 42 vs 42)                 */
/* ------------------------------------------------------------------------- */
static void test_04_confirm_binding(void)
{
    printf("\n== Group 4: RED confirm_intent_id binding ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 4000000LL;
    int64_t ep  = st.epoch;

    sg_request_t req = make_req(SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE,
                                false, ep, now);
    req.intent_id         = 42;
    req.confirm_intent_id = 99;
    req.user_confirmed    = true;
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_UNCONFIRMED,
          "4.1 RED confirm mismatch intent 42 vs 99 -> SG_DENY_UNCONFIRMED");

    req = make_req(SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    req.intent_id         = 42;
    req.confirm_intent_id = 99;
    req.user_confirmed    = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_UNCONFIRMED,
          "4.2 DELETE_FILE confirm mismatch 42 vs 99 -> SG_DENY_UNCONFIRMED");

    req = make_req(SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE, false, ep, now);
    req.intent_id         = 42;
    req.confirm_intent_id = 42;
    req.user_confirmed    = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW && dec.lane == SG_LANE_RED,
          "4.3 RED exact confirm match 42 == 42 allowed (RED)");
}

/* ------------------------------------------------------------------------- */
/* 5. Protected paths blocked                                                 */
/* ------------------------------------------------------------------------- */
typedef enum {
    EXPECT_PROTECTED = 0,
    EXPECT_WILDCARD  = 1,
    EXPECT_ANY_DENY  = 2
} path_expect_t;

typedef struct {
    const char *name;
    const wchar_t *path;
    path_expect_t expect;
} path_case_t;

static void test_05_protected_paths(void)
{
    printf("\n== Group 5: Protected paths blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 5000000LL;
    int64_t ep  = st.epoch;

    static const path_case_t cases[] = {
        { "5.1 C:\\Windows\\System32\\cmd.exe blocked",
          L"C:\\Windows\\System32\\cmd.exe", EXPECT_PROTECTED },
        { "5.2 C:\\Program Files\\App\\x.exe blocked",
          L"C:\\Program Files\\App\\x.exe", EXPECT_PROTECTED },
        { "5.3 C:\\ drive root blocked",
          L"C:\\", EXPECT_PROTECTED },
        { "5.4 C:\\Users\\tanma\\.ssh\\id_ed25519 blocked",
          L"C:\\Users\\tanma\\.ssh\\id_ed25519", EXPECT_PROTECTED },
        { "5.5 traversal C:\\tmp\\..\\Windows\\win.ini blocked",
          L"C:\\tmp\\..\\Windows\\win.ini", EXPECT_PROTECTED },
        { "5.6 wildcard C:\\tmp\\*.txt blocked",
          L"C:\\tmp\\*.txt", EXPECT_WILDCARD },
        { "5.7 ADS C:\\tmp\\a.txt:evil blocked",
          L"C:\\tmp\\a.txt:evil", EXPECT_ANY_DENY },
        { "5.8 UNC \\\\server\\share\\x blocked",
          L"\\\\server\\share\\x", EXPECT_ANY_DENY },
        { "5.9 user root C:\\Users\\tanma blocked",
          L"C:\\Users\\tanma", EXPECT_PROTECTED }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        sg_request_t req = make_req(SG_ACT_EDIT_FILE, cases[i].path,
                                    SG_SCOPE_FILE, false, ep, now);
        sg_decision_t dec = sg_evaluate(&st, &req, now);
        bool ok;
        if (cases[i].expect == EXPECT_PROTECTED) {
            ok = (dec.verdict == SG_DENY_PROTECTED);
        } else if (cases[i].expect == EXPECT_WILDCARD) {
            ok = (dec.verdict == SG_DENY_WILDCARD);
        } else {
            ok = (dec.verdict != SG_ALLOW);
        }
        check(ok, cases[i].name);
        if (!ok) {
            printf("      detail: verdict=%d lane=%d\n",
                   (int)dec.verdict, (int)dec.lane);
        }
    }

    wchar_t canon[SKYDIVE_MAX_PATH_WCHARS] = { 0 };
    bool canon_ok = sg_canonicalize_path(L"C:\\tmp\\..\\Windows\\win.ini",
                                         canon, SKYDIVE_MAX_PATH_WCHARS);
    check(canon_ok, "5.10 sg_canonicalize_path resolves traversal path");
    check(canon_ok && sg_is_protected_path(canon),
          "5.11 canonicalized traversal path is protected");
    check(sg_has_wildcard(L"C:\\tmp\\*.txt"),
          "5.12 sg_has_wildcard detects *.txt");
    check(!sg_has_wildcard(SAFE_FILE),
          "5.13 sg_has_wildcard false for safe file path");
}

/* ------------------------------------------------------------------------- */
/* 6. Scope mismatch blocked                                                  */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    sg_action_t action;
    const wchar_t *path;
    sg_scope_t scope;
    bool is_dir;
} scope_case_t;

static void test_06_scope_mismatch(void)
{
    printf("\n== Group 6: Scope mismatch blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 6000000LL;
    int64_t ep  = st.epoch;

    static const scope_case_t cases[] = {
        { "6.1 DELETE_FILE with target_is_dir=true -> SG_DENY_SCOPE_MISMATCH",
          SG_ACT_DELETE_FILE, SAFE_DIR, SG_SCOPE_FILE, true },
        { "6.2 DELETE_FILE with declared_scope=FOLDER -> SG_DENY_SCOPE_MISMATCH",
          SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FOLDER, false },
        { "6.3 DELETE_FOLDER with declared_scope=FILE -> SG_DENY_SCOPE_MISMATCH",
          SG_ACT_DELETE_FOLDER, SAFE_DIR, SG_SCOPE_FILE, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        sg_request_t req = make_req(cases[i].action, cases[i].path,
                                    cases[i].scope, cases[i].is_dir, ep, now);
        confirm_req(&req, 7);
        sg_decision_t dec = sg_evaluate(&st, &req, now);
        bool ok = (dec.verdict == SG_DENY_SCOPE_MISMATCH);
        check(ok, cases[i].name);
        if (!ok) {
            printf("      detail: verdict=%d lane=%d\n",
                   (int)dec.verdict, (int)dec.lane);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 7. Prompt injection blocked                                                */
/* ------------------------------------------------------------------------- */
static void test_07_prompt_injection(void)
{
    printf("\n== Group 7: Prompt injection blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 7000000LL;
    int64_t ep  = st.epoch;

    sg_request_t req = make_req(SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE,
                                false, ep, now);
    confirm_req(&req, 70);
    req.from_untrusted_screen = true;
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PROMPT_INJ,
          "7.1 untrusted screen OUTBOUND_SEND -> SG_DENY_PROMPT_INJ");

    req = make_req(SG_ACT_SYSTEM_ADMIN, NULL, SG_SCOPE_NONE, false, ep, now);
    confirm_req(&req, 71);
    req.from_untrusted_screen = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PROMPT_INJ,
          "7.2 untrusted screen SYSTEM_ADMIN -> SG_DENY_PROMPT_INJ");

    req = make_req(SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    confirm_req(&req, 72);
    req.from_untrusted_screen = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PROMPT_INJ,
          "7.3 untrusted screen DELETE_FILE -> SG_DENY_PROMPT_INJ");

    req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    req.from_untrusted_screen = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PROMPT_INJ,
          "7.4 untrusted screen EDIT_FILE -> SG_DENY_PROMPT_INJ");

    req = make_req(SG_ACT_READ_ONLY, NULL, SG_SCOPE_NONE, false, ep, now);
    req.from_untrusted_screen = true;
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW,
          "7.5 untrusted screen READ_ONLY still allowed");
}

/* ------------------------------------------------------------------------- */
/* 8. Physical human preemption                                               */
/* ------------------------------------------------------------------------- */
static void test_08_human_preemption(void)
{
    printf("\n== Group 8: Physical human preemption ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 8000000LL;
    int64_t e0  = st.epoch;

    sg_on_human_input(&st);
    check(st.human_preempt != 0, "8.1 sg_on_human_input sets human_preempt");
    check(st.epoch > e0, "8.2 sg_on_human_input bumps epoch");
    int64_t ep = st.epoch;

    sg_request_t req = make_req(SG_ACT_GUI_INPUT, NULL, SG_SCOPE_NONE,
                                false, ep, now);
    confirm_req(&req, 80);
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PREEMPTED,
          "8.3 preempt blocks GUI_INPUT with SG_DENY_PREEMPTED");
    if (dec.verdict != SG_DENY_PREEMPTED) {
        printf("      detail: GUI_INPUT verdict=%d\n", (int)dec.verdict);
    }

    req = make_req(SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    confirm_req(&req, 81);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PREEMPTED,
          "8.4 preempt blocks DELETE_FILE with SG_DENY_PREEMPTED");

    req = make_req(SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE, false, ep, now);
    confirm_req(&req, 82);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_PREEMPTED,
          "8.5 preempt blocks OUTBOUND_SEND with SG_DENY_PREEMPTED");

    req = make_req(SG_ACT_READ_ONLY, NULL, SG_SCOPE_NONE, false, ep, now);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW,
          "8.6 preempt still allows READ_ONLY");

    sg_control_reset(&st);
    check(st.human_preempt == 0 && st.kill_active == 0,
          "8.7 sg_control_reset clears human_preempt and kill_active");

    int64_t now2 = now + 100LL * TICKS_PER_MS;
    int64_t ep2  = st.epoch;
    req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep2, now2);
    dec = sg_evaluate(&st, &req, now2);
    check(dec.verdict == SG_ALLOW,
          "8.8 after reset safe EDIT_FILE allowed again");
}

/* ------------------------------------------------------------------------- */
/* 9. Double-Escape kill-switch                                               */
/* ------------------------------------------------------------------------- */
static void test_09_killswitch(void)
{
    printf("\n== Group 9: Double-Escape kill-switch ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t t0 = 10000000LL;

    bool k = sg_on_escape_key(&st, t0);
    check(!k && st.kill_active == 0,
          "9.1 single Escape does not trigger kill-switch");

    k = sg_on_escape_key(&st, t0 + 700LL * TICKS_PER_MS);
    check(!k && st.kill_active == 0,
          "9.2 second Escape at +700 ms (outside 500 ms) does not trigger");

    sg_control_state_t st2;
    sg_control_init(&st2, QPC_FREQ, ESC_MS);
    int64_t t1 = 20000000LL;

    k = sg_on_escape_key(&st2, t1);
    check(!k && st2.kill_active == 0,
          "9.3 fresh state: first Escape does not trigger");

    int64_t t_kill = t1 + 300LL * TICKS_PER_MS;
    k = sg_on_escape_key(&st2, t_kill);
    check(k && st2.kill_active != 0,
          "9.4 second Escape at +300 ms triggers kill-switch");

    int blocked = 0;
    for (int a = (int)SG_ACT_READ_ONLY; a <= (int)SG_ACT_GUI_INPUT; ++a) {
        sg_action_t act = (sg_action_t)a;
        const wchar_t *path = NULL;
        sg_scope_t scope = SG_SCOPE_NONE;
        bool is_dir = false;
        if (act == SG_ACT_EDIT_FILE || act == SG_ACT_DELETE_FILE) {
            path  = SAFE_FILE;
            scope = SG_SCOPE_FILE;
        } else if (act == SG_ACT_DELETE_FOLDER) {
            path   = SAFE_DIR;
            scope  = SG_SCOPE_FOLDER;
            is_dir = true;
        }
        sg_request_t req = make_req(act, path, scope, is_dir,
                                    st2.epoch, t_kill);
        confirm_req(&req, 90);
        sg_decision_t dec = sg_evaluate(&st2, &req, t_kill);
        if (dec.verdict == SG_DENY_KILLSWITCH) {
            ++blocked;
        } else {
            printf("      detail: action=%d verdict=%d\n",
                   a, (int)dec.verdict);
        }
    }
    check(blocked == 10,
          "9.5 kill-switch blocks all 10 actions with SG_DENY_KILLSWITCH");
    check(st2.kill_active != 0,
          "9.6 kill_active remains set after evaluations");
}

/* ------------------------------------------------------------------------- */
/* 10. Stale QPC epoch, expired age, backwards clock                          */
/* ------------------------------------------------------------------------- */
static void test_10_stale_epoch(void)
{
    printf("\n== Group 10: Stale QPC epoch / expiry / backwards clock ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 30000000LL;
    int64_t ep  = st.epoch;

    sg_request_t req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                                false, ep, now);
    sg_decision_t dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_ALLOW,
          "10.1 baseline EDIT_FILE fresh epoch/qpc allowed");

    req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep - 1, now);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_STALE_EPOCH,
          "10.2 mismatched issued_epoch -> SG_DENY_STALE_EPOCH");

    req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    req.max_age_ms = 2000;
    dec = sg_evaluate(&st, &req, now + 2001LL * TICKS_PER_MS);
    check(dec.verdict == SG_DENY_STALE_EPOCH,
          "10.3 expired request age 2001 ms (>2000 ms) -> SG_DENY_STALE_EPOCH");

    req = make_req(SG_ACT_EDIT_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now + 1000LL);
    dec = sg_evaluate(&st, &req, now);
    check(dec.verdict == SG_DENY_STALE_EPOCH,
          "10.4 backwards clock (now_qpc < issued_qpc) -> SG_DENY_STALE_EPOCH");
}

/* ------------------------------------------------------------------------- */
/* 11. sg_safe_delete_file dry_run                                            */
/* ------------------------------------------------------------------------- */
static void test_11_safe_delete_dry_run(void)
{
    printf("\n== Group 11: sg_safe_delete_file dry_run ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 11000000LL;
    int64_t ep  = st.epoch;

    sg_request_t req = make_req(SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE,
                                false, ep, now);
    confirm_req(&req, 11);
    sg_decision_t dec = { 0 };
    int rc = sg_safe_delete_file(&st, &req, now, true, &dec);
    check(rc == 0, "11.1 dry_run confirmed single safe file returns 0");
    check(dec.use_recycle_bin == true,
          "11.2 dry_run allowed DELETE_FILE sets use_recycle_bin=true");
    check(dec.verdict == SG_ALLOW && dec.lane == SG_LANE_RED,
          "11.3 dry_run decision is SG_ALLOW / RED lane");

    req = make_req(SG_ACT_DELETE_FILE, L"C:\\Windows\\System32\\cmd.exe",
                   SG_SCOPE_FILE, false, ep, now);
    confirm_req(&req, 11);
    sg_decision_t d2 = { 0 };
    rc = sg_safe_delete_file(&st, &req, now, true, &d2);
    check(rc != 0, "11.4 dry_run protected path returns non-zero");
    if (rc == 0) {
        printf("      detail: verdict=%d\n", (int)d2.verdict);
    }

    req = make_req(SG_ACT_DELETE_FILE, SAFE_FILE, SG_SCOPE_FILE,
                   false, ep, now);
    sg_decision_t d3 = { 0 };
    rc = sg_safe_delete_file(&st, &req, now, true, &d3);
    check(rc != 0, "11.5 dry_run unconfirmed DELETE_FILE returns non-zero");
    if (rc == 0) {
        printf("      detail: verdict=%d\n", (int)d3.verdict);
    }

    req = make_req(SG_ACT_DELETE_FILE, SAFE_DIR, SG_SCOPE_FILE,
                   true, ep, now);
    confirm_req(&req, 11);
    sg_decision_t d4 = { 0 };
    rc = sg_safe_delete_file(&st, &req, now, true, &d4);
    check(rc != 0, "11.6 dry_run DELETE_FILE dir target returns non-zero");
    if (rc == 0) {
        printf("      detail: verdict=%d\n", (int)d4.verdict);
    }
}

/* ------------------------------------------------------------------------- */
/* 12. Live Win32 Job Object 100 MB cap                                       */
/* ------------------------------------------------------------------------- */
static void test_12_job_object(void)
{
    printf("\n== Group 12: Win32 Job Object 100 MB RAM cap ==\n");
    void *job = sg_create_ram_job_limit(SKYDIVE_MAX_RAM_BYTES);
    check(job != NULL,
          "12.1 sg_create_ram_job_limit(SKYDIVE_MAX_RAM_BYTES) non-NULL");
    if (job == NULL) {
        return;
    }

    bool assigned = sg_assign_self_to_job(job);
    printf("      NOTE: sg_assign_self_to_job -> %s\n",
           assigned ? "assigned OK" : "not assigned (continuing)");

    size_t ram = sg_get_process_ram_bytes();
    printf("      NOTE: process RAM = %llu bytes (%.2f MB); cap = %llu bytes (%.2f MB)\n",
           (unsigned long long)ram, (double)ram / (1024.0 * 1024.0),
           (unsigned long long)SKYDIVE_MAX_RAM_BYTES,
           (double)SKYDIVE_MAX_RAM_BYTES / (1024.0 * 1024.0));
    check(ram > 0, "12.2 sg_get_process_ram_bytes() > 0");
    check(ram < (size_t)SKYDIVE_MAX_RAM_BYTES,
          "12.3 process RAM < 100 MB cap");

    sg_close_job(job);
}

int main(void)
{
    sg_control_state_t guard_state;
    sg_request_t guard_req;
    printf("Skydive-OS safety_gate adversarial tests (12 groups)\n");
    test_01_green();
    test_02_yellow();
    test_03_red_unconfirmed();
    test_04_confirm_binding();
    test_05_protected_paths();
    test_06_scope_mismatch();
    test_07_prompt_injection();
    test_08_human_preemption();
    test_09_killswitch();
    test_10_stale_epoch();
    test_11_safe_delete_dry_run();
    sg_control_init(&guard_state, QPC_FREQ, ESC_MS);
    guard_req = make_req(SG_ACT_CONFIRMED_GUI_INPUT, NULL, SG_SCOPE_APP, false, guard_state.epoch, 1000000);
    check(sg_evaluate(&guard_state, &guard_req, 1000000).verdict == SG_DENY_UNCONFIRMED,
          "13.3 arbitrary desktop input requires confirmation");
    confirm_req(&guard_req, 2);
    guard_req.confirm_intent_id = 1;
    check(sg_evaluate(&guard_state, &guard_req, 1000000).verdict == SG_DENY_UNCONFIRMED,
          "13.4 arbitrary desktop input rejects mismatched confirmation");
    guard_req.confirm_intent_id = 2;
    check(sg_evaluate(&guard_state, &guard_req, 1000000).verdict == SG_ALLOW,
          "13.5 arbitrary desktop input accepts matching confirmation");
    guard_req = make_req((sg_action_t)999, NULL, SG_SCOPE_NONE, false, 0, 1000000);
    confirm_req(&guard_req, 1);
    check(sg_evaluate(&guard_state, &guard_req, 1000000).verdict == SG_DENY_BAD_INPUT,
          "13.1 unknown action denied even when confirmed");
    guard_req = make_req(SG_ACT_READ_ONLY, NULL, SG_SCOPE_NONE, false, 0, 1000000);
    guard_state.qpc_freq = 0;
    check(sg_evaluate(&guard_state, &guard_req, 1000000).verdict == SG_DENY_BAD_INPUT,
          "13.2 missing monotonic frequency denied");
    test_12_job_object();

    printf("\n=== SUMMARY: %d tests, %d passed, %d failed (12/12 groups covered) ===\n",
           g_total, g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
