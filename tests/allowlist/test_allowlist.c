/*
 * test_allowlist.c - deterministic adversarial suite for allowlist.h (TKT-006).
 * Pure C11 + Win32 safety_gate, zero external framework.
 */
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "allowlist.h"

#define QPC_FREQ      10000000LL
#define TICKS_PER_MS  (QPC_FREQ / 1000LL)
#define ESC_MS        500LL

#define SANDBOX       L"C:\\skydive_sandbox"
#define SANDBOX_FILE  L"C:\\skydive_sandbox\\note.txt"
#define SANDBOX_SUB   L"C:\\skydive_sandbox\\sub\\deeper\\note.txt"
#define SANDBOX_DIR   L"C:\\skydive_sandbox\\olddir"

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
    memset(&r, 0, sizeof(r));
    r.intent_id             = 42;
    r.issued_epoch          = epoch;
    r.issued_qpc            = qpc;
    r.max_age_ms            = 2000;
    r.action                = action;
    r.declared_scope        = scope;
    r.target_path           = path;
    r.target_is_dir         = is_dir;
    r.from_untrusted_screen = false;
    r.confirm_intent_id     = 0;
    r.user_confirmed        = false;
    return r;
}

static void confirm_req(sg_request_t *r, uint64_t id)
{
    r->intent_id         = id;
    r->confirm_intent_id = id;
    r->user_confirmed    = true;
}

static al_config_t enabled_cfg(void)
{
    al_config_t cfg;
    al_config_init(&cfg);
    (void)al_add_sandbox_prefix(&cfg, SANDBOX);
    cfg.enabled = true;
    return cfg;
}

/* ------------------------------------------------------------------------- */
/* 1. Fail-closed config defaults and prefix validation                      */
/* ------------------------------------------------------------------------- */
static void test_01_config(void)
{
    printf("\n== Group 1: fail-closed config + prefix validation ==\n");
    al_config_t cfg;
    al_config_init(&cfg);

    check(!cfg.enabled && cfg.prefix_count == 0,
          "1.1 config_init -> disabled, zero prefixes");
    al_config_init(NULL);
    check(true, "1.2 config_init(NULL) does not crash");

    check(al_add_sandbox_prefix(&cfg, SANDBOX),
          "1.3 add canonical sandbox prefix succeeds");
    check(cfg.prefix_count == 1 && !cfg.enabled,
          "1.4 adding prefix does not auto-enable allowlist");
    check(!al_add_sandbox_prefix(&cfg, SANDBOX),
          "1.5 duplicate prefix rejected");
    check(!al_add_sandbox_prefix(NULL, SANDBOX),
          "1.6 NULL config rejected");
    check(!al_add_sandbox_prefix(&cfg, NULL),
          "1.7 NULL prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L""),
          "1.8 empty prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\skydive_sandbox\\*"),
          "1.9 wildcard '*' prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\skydive_sandbox\\?"),
          "1.10 wildcard '?' prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"\\\\server\\share\\sandbox"),
          "1.11 UNC prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"//server/share/sandbox"),
          "1.12 forward-slash UNC prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\"),
          "1.13 drive root C:\\ rejected");
    check(!al_add_sandbox_prefix(&cfg, L"D:\\"),
          "1.14 drive root D:\\ rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\Windows"),
          "1.15 C:\\Windows prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\Windows\\System32"),
          "1.16 System32 prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\Program Files\\App"),
          "1.17 Program Files prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\Users\\alice"),
          "1.18 profile root prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\skydive_sandbox\\credentials"),
          "1.19 credentials prefix rejected");
    check(!al_add_sandbox_prefix(&cfg, L"C:\\skydive_sandbox\\a.txt:ads"),
          "1.20 ADS prefix rejected");
    check(cfg.prefix_count == 1, "1.21 rejected prefixes not stored");

    /* Trailing slash should normalize to the same prefix and still work. */
    al_config_t cfg2;
    al_config_init(&cfg2);
    check(al_add_sandbox_prefix(&cfg2, L"C:\\skydive_sandbox\\"),
          "1.22 trailing slash prefix accepted");
    check(al_target_in_sandbox(&cfg2, SANDBOX_FILE),
          "1.23 trailing-slash prefix matches child file");

    /* Capacity bound. */
    al_config_t cap;
    al_config_init(&cap);
    bool all_ok = true;
    for (size_t i = 0; i < AL_MAX_PREFIXES; ++i) {
        wchar_t p[64];
        swprintf(p, 64, L"C:\\sandbox_%u", (unsigned)i);
        if (!al_add_sandbox_prefix(&cap, p)) all_ok = false;
    }
    check(all_ok && cap.prefix_count == AL_MAX_PREFIXES,
          "1.24 fills all fixed prefix slots");
    check(!al_add_sandbox_prefix(&cap, L"C:\\sandbox_extra"),
          "1.25 overflow prefix rejected");
    check(cap.prefix_count == AL_MAX_PREFIXES,
          "1.26 prefix_count stays bounded after overflow");
}

/* ------------------------------------------------------------------------- */
/* 2. Disabled allowlist = draft-and-pause default                            */
/* ------------------------------------------------------------------------- */
static void test_02_disabled_draft_pause(void)
{
    printf("\n== Group 2: disabled allowlist keeps draft-and-pause ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 1000000LL;
    int64_t ep  = st.epoch;

    al_config_t cfg;
    al_config_init(&cfg);
    (void)al_add_sandbox_prefix(&cfg, SANDBOX);

    sg_request_t req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                                SG_SCOPE_FILE, false, ep, now);
    al_result_t res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          res.outcome == AL_RESULT_DRAFT_AND_PAUSE &&
          !res.allowlist_used,
          "2.1 disabled DELETE_FILE in sandbox -> draft-and-pause");

    req = make_req(SG_ACT_DELETE_FOLDER, SANDBOX_DIR,
                   SG_SCOPE_FOLDER, true, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          res.outcome == AL_RESULT_DRAFT_AND_PAUSE &&
          !res.allowlist_used,
          "2.2 disabled DELETE_FOLDER in sandbox -> draft-and-pause");

    cfg.enabled = false;
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          res.outcome == AL_RESULT_DRAFT_AND_PAUSE,
          "2.3 explicitly disabled config behaves same");

    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(NULL, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          res.outcome == AL_RESULT_DRAFT_AND_PAUSE,
          "2.4 NULL config fail-closed draft-and-pause");

    req = make_req(SG_ACT_READ_ONLY, NULL, SG_SCOPE_NONE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.outcome == AL_RESULT_ALLOWED && !res.allowlist_used,
          "2.5 GREEN read still allowed without allowlist");
}

/* ------------------------------------------------------------------------- */
/* 3. Enabled allowlist permits only explicit sandbox Recycle-Bin deletes    */
/* ------------------------------------------------------------------------- */
static void test_03_enabled_allows_sandbox(void)
{
    printf("\n== Group 3: enabled allowlist allows sandbox deletes ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 2000000LL;
    int64_t ep  = st.epoch;
    al_config_t cfg = enabled_cfg();

    sg_request_t req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                                SG_SCOPE_FILE, false, ep, now);
    al_result_t res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.decision.lane == SG_LANE_RED &&
          res.decision.use_recycle_bin &&
          res.outcome == AL_RESULT_ALLOWLISTED &&
          res.allowlist_used,
          "3.1 unconfirmed sandbox file delete allowlisted w/ recycle bin");

    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_SUB,
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.decision.use_recycle_bin && res.allowlist_used,
          "3.2 nested sandbox descendant allowlisted");

    req = make_req(SG_ACT_DELETE_FILE,
                   L"c:/SKYDIVE_SANDBOX/NoTe.TxT",
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW && res.allowlist_used,
          "3.3 case + forward-slash variant allowlisted");

    req = make_req(SG_ACT_DELETE_FOLDER, SANDBOX_DIR,
                   SG_SCOPE_FOLDER, true, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.decision.lane == SG_LANE_RED &&
          res.decision.use_recycle_bin &&
          res.outcome == AL_RESULT_ALLOWLISTED &&
          res.allowlist_used,
          "3.4 folder-scoped sandbox dir delete allowlisted");

    req = make_req(SG_ACT_DELETE_FOLDER, L"C:\\skydive_sandbox\\sub\\deep",
                   SG_SCOPE_FOLDER, true, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.decision.use_recycle_bin && res.allowlist_used,
          "3.5 nested sandbox folder delete allowlisted");

    /* Already-confirmed request is normal path, not allowlist override. */
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    confirm_req(&req, 99);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_ALLOW &&
          res.outcome == AL_RESULT_ALLOWED && !res.allowlist_used,
          "3.6 normal user-confirmed delete not flagged allowlist_used");

    /* Zero intent_id cannot be bridged by allowlist. */
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    req.intent_id = 0;
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          !res.allowlist_used,
          "3.7 intent_id==0 stays blocked even inside sandbox");

    /* Target equal to sandbox prefix itself is not a strict descendant. */
    req = make_req(SG_ACT_DELETE_FOLDER, SANDBOX,
                   SG_SCOPE_FOLDER, true, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          !res.allowlist_used,
          "3.8 deleting sandbox root itself blocked");

    /* Sibling prefix boundary: sandbox_evil is not inside sandbox. */
    req = make_req(SG_ACT_DELETE_FILE,
                   L"C:\\skydive_sandbox_evil\\note.txt",
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          !res.allowlist_used,
          "3.9 sibling prefix boundary not fooled");

    /* Unconfigured folder outside prefix stays blocked. */
    req = make_req(SG_ACT_DELETE_FILE, L"C:\\other_sandbox\\note.txt",
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          !res.allowlist_used,
          "3.10 non-prefix folder stays blocked");
}

/* ------------------------------------------------------------------------- */
/* 4. Protected / invalid paths stay hard-blocked even when enabled          */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    const wchar_t *path;
    sg_action_t action;
    sg_scope_t scope;
    bool is_dir;
    sg_verdict_t expected;
} deny_case_t;

static void test_04_protected_paths(void)
{
    printf("\n== Group 4: protected / malformed paths remain blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 3000000LL;
    int64_t ep  = st.epoch;
    al_config_t cfg = enabled_cfg();

    static const deny_case_t cases[] = {
        { "4.1 C:\\Windows\\Temp\\x.tmp blocked",
          L"C:\\Windows\\Temp\\x.tmp", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.2 C:\\Windows\\System32\\cmd.exe blocked",
          L"C:\\Windows\\System32\\cmd.exe", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.3 D:\\Windows\\x.dll blocked",
          L"D:\\Windows\\x.dll", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.4 embedded System32 blocked",
          L"C:\\skydive_sandbox\\System32\\x.dll", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.5 Program Files blocked",
          L"C:\\Program Files\\App\\x.dll", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.6 Program Files (x86) blocked",
          L"C:\\Program Files (x86)\\App\\x.dll", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.7 C:\\ drive root blocked",
          L"C:\\", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.8 D:\\ drive root blocked",
          L"D:\\", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.9 wildcard * blocked",
          L"C:\\skydive_sandbox\\*.txt", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_WILDCARD },
        { "4.10 wildcard ? blocked",
          L"C:\\skydive_sandbox\\note?.txt", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_WILDCARD },
        { "4.11 ADS colon blocked",
          L"C:\\skydive_sandbox\\note.txt:hidden", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.12 UNC \\\\server blocked",
          L"\\\\server\\share\\note.txt", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.13 UNC //server blocked",
          L"//server/share/note.txt", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.14 credentials path blocked",
          L"C:\\skydive_sandbox\\credentials\\key.txt", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.15 .ssh vault blocked",
          L"C:\\Users\\alice\\.ssh\\id_rsa", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.16 profile root blocked",
          L"C:\\Users\\alice", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.17 $Recycle.Bin blocked",
          L"C:\\$Recycle.Bin\\S-1-5-21\\x", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.18 parent traversal to Windows blocked",
          L"C:\\skydive_sandbox\\..\\Windows\\x.tmp", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED },
        { "4.19 ProgramData blocked",
          L"C:\\ProgramData\\x.dat", SG_ACT_DELETE_FILE, SG_SCOPE_FILE, false,
          SG_DENY_PROTECTED }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        sg_request_t req = make_req(cases[i].action, cases[i].path,
                                    cases[i].scope, cases[i].is_dir, ep, now);
        al_result_t res = al_evaluate(&cfg, &st, &req, now);
        bool ok = res.decision.verdict == cases[i].expected &&
                  res.outcome == AL_RESULT_BLOCKED &&
                  !res.allowlist_used;
        check(ok, cases[i].name);
        if (!ok) {
            printf("      detail: verdict=%d outcome=%d used=%d\n",
                   (int)res.decision.verdict, (int)res.outcome,
                   (int)res.allowlist_used);
        }
    }

    /* Direct helper checks fail closed too. */
    check(!al_target_in_sandbox(&cfg, L"C:\\Windows\\x.tmp"),
          "4.20 helper rejects Windows target");
    check(!al_target_in_sandbox(&cfg, L"C:\\skydive_sandbox\\*.txt"),
          "4.21 helper rejects wildcard target");
    check(!al_target_in_sandbox(&cfg, L"\\\\server\\share\\x"),
          "4.22 helper rejects UNC target");
    check(!al_target_in_sandbox(&cfg, L"C:\\skydive_sandbox"),
          "4.23 helper rejects exact prefix target");
    check(!al_target_in_sandbox(&cfg, NULL),
          "4.24 helper rejects NULL target");
}

/* ------------------------------------------------------------------------- */
/* 5. Folder-scope mismatches stay blocked even when enabled                 */
/* ------------------------------------------------------------------------- */
static void test_05_scope_mismatch(void)
{
    printf("\n== Group 5: folder-scope mismatches remain blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 4000000LL;
    int64_t ep  = st.epoch;
    al_config_t cfg = enabled_cfg();

    sg_request_t req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                                SG_SCOPE_FILE, true, ep, now);
    al_result_t res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_SCOPE_MISMATCH &&
          !res.allowlist_used,
          "5.1 DELETE_FILE marked directory -> scope mismatch");

    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FOLDER, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_SCOPE_MISMATCH &&
          !res.allowlist_used,
          "5.2 DELETE_FILE declared FOLDER -> scope mismatch");

    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_APP, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_SCOPE_MISMATCH &&
          !res.allowlist_used,
          "5.3 DELETE_FILE declared APP -> scope mismatch");

    req = make_req(SG_ACT_DELETE_FOLDER, SANDBOX_DIR,
                   SG_SCOPE_FILE, true, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_SCOPE_MISMATCH &&
          !res.allowlist_used,
          "5.4 DELETE_FOLDER declared FILE -> scope mismatch");

    req = make_req(SG_ACT_DELETE_FOLDER, SANDBOX_DIR,
                   SG_SCOPE_FOLDER, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict != SG_ALLOW && !res.allowlist_used &&
          (res.decision.verdict == SG_DENY_SCOPE_MISMATCH ||
           res.decision.verdict == SG_DENY_UNCONFIRMED),
          "5.5 DELETE_FOLDER marked file -> stays blocked");
}

/* ------------------------------------------------------------------------- */
/* 6. Non-delete RED actions never allowlisted                               */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    sg_action_t action;
    const wchar_t *path;
    sg_scope_t scope;
} nondelete_case_t;

static void test_06_other_red_actions(void)
{
    printf("\n== Group 6: OUTBOUND_SEND/FINANCIAL/SYSTEM_ADMIN/BULK blocked ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 5000000LL;
    int64_t ep  = st.epoch;
    al_config_t cfg = enabled_cfg();

    static const nondelete_case_t cases[] = {
        { "6.1 BULK_OP inside sandbox path blocked",
          SG_ACT_BULK_OP, SANDBOX_FILE, SG_SCOPE_FILE },
        { "6.2 BULK_OP no path blocked",
          SG_ACT_BULK_OP, NULL, SG_SCOPE_NONE },
        { "6.3 OUTBOUND_SEND (YouTube publish) blocked",
          SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE },
        { "6.4 OUTBOUND_SEND with sandbox path blocked",
          SG_ACT_OUTBOUND_SEND, SANDBOX_FILE, SG_SCOPE_FILE },
        { "6.5 FINANCIAL blocked",
          SG_ACT_FINANCIAL, NULL, SG_SCOPE_NONE },
        { "6.6 FINANCIAL with sandbox path blocked",
          SG_ACT_FINANCIAL, SANDBOX_FILE, SG_SCOPE_FILE },
        { "6.7 SYSTEM_ADMIN blocked",
          SG_ACT_SYSTEM_ADMIN, NULL, SG_SCOPE_NONE },
        { "6.8 SYSTEM_ADMIN with sandbox path blocked",
          SG_ACT_SYSTEM_ADMIN, SANDBOX_FILE, SG_SCOPE_FILE }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        sg_request_t req = make_req(cases[i].action, cases[i].path,
                                    cases[i].scope, false, ep, now);
        al_result_t res = al_evaluate(&cfg, &st, &req, now);
        bool ok = res.decision.verdict == SG_DENY_UNCONFIRMED &&
                  res.decision.lane == SG_LANE_RED &&
                  res.outcome == AL_RESULT_DRAFT_AND_PAUSE &&
                  !res.allowlist_used && !res.decision.use_recycle_bin;
        check(ok, cases[i].name);
        if (!ok) {
            printf("      detail: verdict=%d lane=%d used=%d\n",
                   (int)res.decision.verdict, (int)res.decision.lane,
                   (int)res.allowlist_used);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* 7. Control-state hard blocks remain enforced                              */
/* ------------------------------------------------------------------------- */
static void test_07_control_state(void)
{
    printf("\n== Group 7: kill-switch/preempt/epoch/QPC/untrusted blocked ==\n");
    int64_t now = 6000000LL;
    al_config_t cfg = enabled_cfg();
    sg_request_t req;
    al_result_t res;

    /* Kill-switch via double Escape. */
    sg_control_state_t ks;
    sg_control_init(&ks, QPC_FREQ, ESC_MS);
    int64_t ep_ks = ks.epoch;
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep_ks, now);
    bool first = sg_on_escape_key(&ks, now);
    bool second = sg_on_escape_key(&ks, now + 100 * TICKS_PER_MS);
    res = al_evaluate(&cfg, &ks, &req, now + 100 * TICKS_PER_MS);
    check(!first && second && ks.kill_active != 0,
          "7.1 double-Escape triggers kill-switch state");
    check(res.decision.verdict == SG_DENY_KILLSWITCH &&
          !res.allowlist_used && res.outcome == AL_RESULT_BLOCKED,
          "7.2 allowlist cannot bypass active kill-switch");

    /* Manual kill flag. */
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    st.kill_active = 1;
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_KILLSWITCH && !res.allowlist_used,
          "7.3 kill_active=1 hard-blocked");

    /* Human preemption. */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    sg_on_human_input(&st);
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_PREEMPTED && !res.allowlist_used,
          "7.4 human preemption hard-blocked");

    /* Stale epoch. */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch - 1, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_STALE_EPOCH && !res.allowlist_used,
          "7.5 stale epoch hard-blocked");

    /* Stale QPC (too old). */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch, now);
    res = al_evaluate(&cfg, &st, &req,
                      now + 2001 * TICKS_PER_MS);
    check(res.decision.verdict == SG_DENY_STALE_EPOCH && !res.allowlist_used,
          "7.6 stale QPC age > max_age_ms hard-blocked");

    /* Future / reversed QPC. */
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch, now);
    res = al_evaluate(&cfg, &st, &req, now - 10);
    check(res.decision.verdict == SG_DENY_STALE_EPOCH && !res.allowlist_used,
          "7.7 reversed QPC timestamp hard-blocked");

    /* Untrusted screen text requesting delete. */
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, st.epoch, now);
    req.from_untrusted_screen = true;
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_PROMPT_INJ && !res.allowlist_used,
          "7.8 untrusted screen text hard-blocked");

    /* Untrusted screen text requesting publish/financial/admin. */
    req = make_req(SG_ACT_OUTBOUND_SEND, NULL, SG_SCOPE_NONE,
                   false, st.epoch, now);
    req.from_untrusted_screen = true;
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_PROMPT_INJ && !res.allowlist_used,
          "7.9 untrusted screen publish hard-blocked");

    req = make_req(SG_ACT_SYSTEM_ADMIN, NULL, SG_SCOPE_NONE,
                   false, st.epoch, now);
    req.from_untrusted_screen = true;
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_PROMPT_INJ && !res.allowlist_used,
          "7.10 untrusted screen admin hard-blocked");
}

/* ------------------------------------------------------------------------- */
/* 8. Bad input / fail-closed edges                                          */
/* ------------------------------------------------------------------------- */
static void test_08_bad_input(void)
{
    printf("\n== Group 8: bad input and fail-closed edges ==\n");
    sg_control_state_t st;
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    int64_t now = 7000000LL;
    int64_t ep  = st.epoch;
    al_config_t cfg = enabled_cfg();

    al_result_t res = al_evaluate(&cfg, NULL, NULL, now);
    check(res.decision.verdict == SG_DENY_BAD_INPUT &&
          res.outcome == AL_RESULT_BLOCKED && !res.allowlist_used,
          "8.1 NULL control/request -> bad input blocked");

    sg_request_t req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                                SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, NULL, &req, now);
    check(res.decision.verdict == SG_DENY_BAD_INPUT && !res.allowlist_used,
          "8.2 NULL control state -> bad input blocked");

    res = al_evaluate(&cfg, &st, NULL, now);
    check(res.decision.verdict == SG_DENY_BAD_INPUT && !res.allowlist_used,
          "8.3 NULL request -> bad input blocked");

    req = make_req(SG_ACT_DELETE_FILE, NULL,
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_BAD_INPUT && !res.allowlist_used,
          "8.4 missing target path -> bad input blocked");

    req = make_req(SG_ACT_DELETE_FILE, L"",
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_BAD_INPUT && !res.allowlist_used,
          "8.5 empty target path -> bad input blocked");

    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    req.max_age_ms = 1;
    res = al_evaluate(&cfg, &st, &req, now + 5 * TICKS_PER_MS);
    check(res.decision.verdict == SG_DENY_STALE_EPOCH && !res.allowlist_used,
          "8.6 tiny max_age_ms expiry hard-blocked");

    /* Enabled but zero configured prefixes cannot allowlist anything. */
    al_config_t empty;
    al_config_init(&empty);
    empty.enabled = true;
    req = make_req(SG_ACT_DELETE_FILE, SANDBOX_FILE,
                   SG_SCOPE_FILE, false, ep, now);
    res = al_evaluate(&empty, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED &&
          !res.allowlist_used && res.outcome == AL_RESULT_DRAFT_AND_PAUSE,
          "8.7 enabled with zero prefixes stays fail-closed");

    /* Confirm id mismatch does not get bridged for non-sandbox target. */
    req = make_req(SG_ACT_DELETE_FILE, L"C:\\other_sandbox\\note.txt",
                   SG_SCOPE_FILE, false, ep, now);
    req.user_confirmed = true;
    req.confirm_intent_id = 123;
    res = al_evaluate(&cfg, &st, &req, now);
    check(res.decision.verdict == SG_DENY_UNCONFIRMED && !res.allowlist_used,
          "8.8 mismatched confirm_intent_id stays blocked outside sandbox");
}

int main(void)
{
    printf("=== TKT-006 allowlist test suite ===\n");
    test_01_config();
    test_02_disabled_draft_pause();
    test_03_enabled_allows_sandbox();
    test_04_protected_paths();
    test_05_scope_mismatch();
    test_06_other_red_actions();
    test_07_control_state();
    test_08_bad_input();

    printf("\n=== SUMMARY: %d/%d [PASS], %d [FAIL] ===\n",
           g_total - g_failed, g_total, g_failed);
    return g_failed == 0 ? 0 : 1;
}
