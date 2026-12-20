/*
 * test_launcher.c - deterministic + live Win32 Job Object breakaway tests
 * for launcher.h / launcher.c. Pure C11, zero external framework, zero heap.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "launcher.h"

#define QPC_FREQ      10000000LL
#define TICKS_PER_MS  (QPC_FREQ / 1000LL)
#define ESC_MS        500LL

#define SAFE_EXE      L"C:\\skydive_sandbox\\demo_app.exe"
#define CHROME_EXE    L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"
#define EDGE_EXE      L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe"
#define CMD_EXE       L"C:\\Windows\\System32\\cmd.exe"
#define PS_EXE        L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe"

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

static bool ascii_to_wide(const char *src, wchar_t *dst, size_t dst_chars)
{
    size_t i = 0;
    if (!src || !dst || dst_chars < 2) return false;
    while (src[i] != '\0') {
        unsigned char c = (unsigned char)src[i];
        if (c >= 0x80 || i + 1 >= dst_chars) return false;
        dst[i] = (wchar_t)c;
        ++i;
    }
    dst[i] = L'\0';
    return true;
}

static sg_request_t make_launch_req(sg_action_t action,
                                    sg_scope_t  scope,
                                    int64_t     epoch,
                                    int64_t     qpc)
{
    sg_request_t r;
    memset(&r, 0, sizeof(r));
    r.intent_id             = 42;
    r.issued_epoch          = epoch;
    r.issued_qpc            = qpc;
    r.max_age_ms            = 2000;
    r.action                = action;
    r.declared_scope        = scope;
    r.target_path           = NULL;
    r.target_is_dir         = false;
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

static bool get_self_exe(wchar_t *out, size_t out_chars)
{
    DWORD n;
    if (!out || out_chars < 6 || out_chars > (size_t)0xFFFFFFFFu) return false;
    n = GetModuleFileNameW(NULL, out, (DWORD)out_chars);
    return n > 0 && (size_t)n < out_chars;
}

static bool build_subproc_cmdline(const wchar_t *exe,
                                  const wchar_t *args,
                                  wchar_t       *out,
                                  size_t         out_chars)
{
    size_t elen = wcslen(exe);
    size_t alen = args ? wcslen(args) : 0;
    size_t pos = 0;
    if (elen + 3 + (alen ? alen + 1 : 0) >= out_chars) return false;
    out[pos++] = L'"';
    memcpy(out + pos, exe, elen * sizeof(wchar_t));
    pos += elen;
    out[pos++] = L'"';
    if (alen > 0) {
        out[pos++] = L' ';
        memcpy(out + pos, args, alen * sizeof(wchar_t));
        pos += alen;
    }
    out[pos] = L'\0';
    return true;
}

/* ---------- helper subprocess modes ---------- */

static int mode_child_signal(const char *ev_name)
{
    wchar_t wev[128];
    HANDLE h;
    if (!ascii_to_wide(ev_name, wev, 128)) return 2;
    h = OpenEventW(EVENT_MODIFY_STATE, FALSE, wev);
    if (!h) return 3;
    SetEvent(h);
    CloseHandle(h);
    return 0;
}

static int mode_child_wait(const char *ev_name)
{
    wchar_t wev[128];
    HANDLE h;
    DWORD w;
    if (!ascii_to_wide(ev_name, wev, 128)) return 2;
    h = OpenEventW(SYNCHRONIZE, FALSE, wev);
    if (!h) return 3;
    w = WaitForSingleObject(h, 8000);
    CloseHandle(h);
    return (w == WAIT_OBJECT_0) ? 0 : 4;
}

/*
 * Runs inside a dedicated subprocess so assigning itself to a job with
 * KILL_ON_JOB_CLOSE never terminates the main test runner before SUMMARY.
 *
 * Output protocol (ASCII single line on stdout):
 *   HOST assigned=%d parent_in_job=%d launch_rc=%d child_pid=%u child_in_job=%d
 *        stay_pid=%u stay_in_job=%d parent_ram=%llu
 */
static int mode_job_host(const char *ev_release_name)
{
    wchar_t self_exe[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t child_args[160];
    wchar_t wev[128];
    wchar_t stay_cmd[SG_LAUNCH_MAX_CMDLINE];
    void *job;
    BOOL parent_in_job = FALSE;
    BOOL child_in_job = TRUE;
    BOOL stay_in_job = FALSE;
    bool assigned;
    sg_control_state_t st;
    sg_request_t req;
    sg_decision_t dec;
    uint32_t child_pid = 0;
    uint32_t stay_pid = 0;
    int launch_rc;
    HANDLE hChild = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    size_t ram;

    if (!get_self_exe(self_exe, SKYDIVE_MAX_PATH_WCHARS)) return 10;
    if (!ascii_to_wide(ev_release_name, wev, 128)) return 11;

    job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    if (!job) return 12;

    assigned = sg_assign_self_to_job(job);
    IsProcessInJob(GetCurrentProcess(), (HANDLE)job, &parent_in_job);
    ram = sg_get_process_ram_bytes();

    if (swprintf(child_args, 160, L"--child-wait %ls", wev) < 0) return 11;
    child_args[159] = L'\0';

    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, 1000LL);
    memset(&dec, 0, sizeof(dec));
    launch_rc = sg_launch_detached(&st, &req, 1000LL, self_exe, child_args,
                                   false, &dec, &child_pid);

    if (launch_rc == SG_LAUNCH_OK && child_pid != 0) {
        hChild = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                             FALSE, child_pid);
        if (hChild) {
            if (!IsProcessInJob(hChild, (HANDLE)job, &child_in_job)) {
                child_in_job = TRUE; /* fail closed if query fails */
            }
            CloseHandle(hChild);
        }
    }

    /* Spawn a regular non-breakaway child to prove KILL_ON_JOB_CLOSE still binds it. */
    if (build_subproc_cmdline(self_exe, child_args, stay_cmd, SG_LAUNCH_MAX_CMDLINE)) {
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = NULL;
        si.hStdOutput = NULL;
        si.hStdError = NULL;
        memset(&pi, 0, sizeof(pi));
        if (CreateProcessW(self_exe, stay_cmd, NULL, NULL, FALSE, DETACHED_PROCESS,
                           NULL, NULL, &si, &pi)) {
            stay_pid = (uint32_t)pi.dwProcessId;
            if (!IsProcessInJob(pi.hProcess, (HANDLE)job, &stay_in_job)) {
                stay_in_job = FALSE;
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    printf("HOST assigned=%d parent_in_job=%d launch_rc=%d child_pid=%u child_in_job=%d "
           "stay_pid=%u stay_in_job=%d parent_ram=%llu\n",
           assigned ? 1 : 0,
           parent_in_job ? 1 : 0,
           launch_rc,
           child_pid,
           child_in_job ? 1 : 0,
           stay_pid,
           stay_in_job ? 1 : 0,
           (unsigned long long)ram);
    fflush(stdout);

    /*
     * Do NOT call sg_close_job() before returning if assigned, because this
     * process is inside the job; process exit closes the last handle, which
     * triggers KILL_ON_JOB_CLOSE for non-breakaway children (stay_pid) while
     * the detached child (child_pid) survives.
     */
    return 0;
}

/*
 * Assigns itself to a NON-breakaway job (sg_create_ram_job_limit) and proves
 * sg_launch_detached() fails closed with SG_LAUNCH_ERR_BREAKAWAY.
 */
static int mode_nobrk_host(void)
{
    wchar_t self_exe[SKYDIVE_MAX_PATH_WCHARS];
    void *job;
    bool assigned;
    BOOL in_job = FALSE;
    sg_control_state_t st;
    sg_request_t req;
    sg_decision_t dec;
    uint32_t pid = 9999;
    int rc;

    if (!get_self_exe(self_exe, SKYDIVE_MAX_PATH_WCHARS)) return 20;
    job = sg_create_ram_job_limit(SKYDIVE_MAX_RAM_BYTES);
    if (!job) return 21;

    assigned = sg_assign_self_to_job(job);
    IsProcessInJob(GetCurrentProcess(), (HANDLE)job, &in_job);

    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, 1000LL);
    memset(&dec, 0, sizeof(dec));
    rc = sg_launch_detached(&st, &req, 1000LL, self_exe, L"--child-signal none",
                            false, &dec, &pid);

    printf("NOBRK assigned=%d in_job=%d rc=%d pid=%u\n",
           assigned ? 1 : 0, in_job ? 1 : 0, rc, pid);
    fflush(stdout);
    return 0;
}

static bool run_capture_stdout(const wchar_t *exe,
                               const wchar_t *args,
                               char          *out_buf,
                               size_t         out_size,
                               DWORD         *out_exit)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE rpipe = NULL, wpipe = NULL;
    wchar_t cmdline[SG_LAUNCH_MAX_CMDLINE];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    size_t total = 0;
    DWORD exit_code = 999;

    out_buf[0] = '\0';
    if (out_exit) *out_exit = exit_code;
    if (!build_subproc_cmdline(exe, args, cmdline, SG_LAUNCH_MAX_CMDLINE)) return false;

    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 0)) return false;
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    memset(&pi, 0, sizeof(pi));

    if (!CreateProcessW(exe, cmdline, NULL, NULL, TRUE, 0,
                        NULL, NULL, &si, &pi)) {
        CloseHandle(rpipe);
        CloseHandle(wpipe);
        return false;
    }
    CloseHandle(wpipe);

    while (total + 1 < out_size) {
        DWORD got = 0;
        if (!ReadFile(rpipe, out_buf + total, (DWORD)(out_size - 1 - total), &got, NULL) ||
            got == 0) {
            break;
        }
        total += got;
    }
    out_buf[total] = '\0';
    CloseHandle(rpipe);

    WaitForSingleObject(pi.hProcess, 10000);
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out_exit) *out_exit = exit_code;
    return true;
}

/* ---------- test groups ---------- */

static void test_01_gate_denials_never_spawn(const wchar_t *self_exe)
{
    sg_control_state_t st;
    sg_request_t req;
    sg_decision_t dec;
    uint32_t pid = 12345;
    int rc;
    int64_t now = 5000000LL;
    char ev_ascii[64];
    wchar_t wev[64];
    wchar_t sig_args[128];
    HANDLE ev;

    printf("\n== Group 1: safety_gate denials never spawn ==\n");
    sprintf(ev_ascii, "Local\\skydive_deny_%lu", (unsigned long)GetCurrentProcessId());
    ascii_to_wide(ev_ascii, wev, 64);
    ev = CreateEventW(NULL, TRUE, FALSE, wev);
    if (swprintf(sig_args, 128, L"--child-signal %ls", wev) < 0) {
        if (ev) CloseHandle(ev);
        check(false, "1.0 swprintf sig_args failed");
        return;
    }
    sig_args[127] = L'\0';

    /* NULL state / req */
    memset(&dec, 0, sizeof(dec));
    rc = sg_launch_detached(NULL, NULL, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_BAD_INPUT && pid == 0,
          "1.1 NULL st/req denied with pid=0");

    /* Kill-switch active */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    sg_on_escape_key(&st, now);
    sg_on_escape_key(&st, now + 100 * TICKS_PER_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now + 100 * TICKS_PER_MS);
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now + 100 * TICKS_PER_MS, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_KILLSWITCH && pid == 0,
          "1.2 kill-switch blocks launch");

    /* Human preemption */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    sg_on_human_input(&st);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PREEMPTED && pid == 0,
          "1.3 human_preempt blocks launch");

    /* Stale epoch */
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch + 1, now);
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_STALE_EPOCH && pid == 0,
          "1.4 stale epoch blocks launch");

    /* Expired QPC */
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now + 3000 * TICKS_PER_MS, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_STALE_EPOCH && pid == 0,
          "1.5 expired QPC blocks launch");

    /* Unconfirmed RED SYSTEM_ADMIN */
    req = make_launch_req(SG_ACT_SYSTEM_ADMIN, SG_SCOPE_APP, st.epoch, now);
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_UNCONFIRMED && pid == 0,
          "1.6 unconfirmed SYSTEM_ADMIN denied");

    /* Mismatched confirm_intent_id */
    req.user_confirmed = true;
    req.confirm_intent_id = req.intent_id + 1;
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_UNCONFIRMED && pid == 0,
          "1.7 mismatched confirm_intent_id denied");

    /* Untrusted screen on YELLOW */
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);
    req.from_untrusted_screen = true;
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROMPT_INJ && pid == 0,
          "1.8 from_untrusted_screen on GUI_INPUT denied");

    /* Untrusted screen attempting GREEN action bypass */
    req = make_launch_req(SG_ACT_READ_ONLY, SG_SCOPE_APP, st.epoch, now);
    req.from_untrusted_screen = true;
    pid = 12345;
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROMPT_INJ && pid == 0,
          "1.9 from_untrusted_screen on READ_ONLY bypass denied");

    /* Action confusion (READ_ONLY / FOCUS_OR_HUD / DELETE_FILE) */
    req = make_launch_req(SG_ACT_READ_ONLY, SG_SCOPE_APP, st.epoch, now);
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_SCOPE_MISMATCH && pid == 0,
          "1.10 READ_ONLY action rejected for process launch");

    req = make_launch_req(SG_ACT_FOCUS_OR_HUD, SG_SCOPE_APP, st.epoch, now);
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_SCOPE_MISMATCH && pid == 0,
          "1.11 FOCUS_OR_HUD action rejected for process launch");

    /* Scope mismatch */
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_FILE, st.epoch, now);
    rc = sg_launch_detached(&st, &req, now, self_exe, sig_args, false, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_SCOPE_MISMATCH && pid == 0,
          "1.12 SG_SCOPE_FILE rejected for process launch");

    /* Confirm none of the denied live attempts actually spawned a process. */
    check(ev != NULL && WaitForSingleObject(ev, 80) == WAIT_TIMEOUT,
          "1.13 marker event stayed unsignaled (zero denied spawns)");
    if (ev) CloseHandle(ev);
}

static void test_02_path_and_args_validation(void)
{
    sg_control_state_t st;
    sg_request_t req;
    sg_decision_t dec;
    uint32_t pid = 0;
    int64_t now = 6000000LL;
    wchar_t huge_args[SG_LAUNCH_MAX_CMDLINE + 32];
    int rc;

    printf("\n== Group 2: exe_path & args validation ==\n");
    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);

    rc = sg_launch_detached(&st, &req, now, NULL, NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.1 NULL exe_path rejected");

    rc = sg_launch_detached(&st, &req, now, L"", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.2 empty exe_path rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\*.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_WILDCARD,
          "2.3 wildcard * in exe_path rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\a?p.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_WILDCARD,
          "2.4 wildcard ? in exe_path rejected");

    rc = sg_launch_detached(&st, &req, now, CMD_EXE, L"/c exit 0", true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.5 C:\\Windows\\System32\\cmd.exe rejected");

    rc = sg_launch_detached(&st, &req, now, PS_EXE, NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.6 powershell.exe rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\Program Files\\Evil\\trojan.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.7 non-allowlisted Program Files exe rejected");

    rc = sg_launch_detached(&st, &req, now,
                            L"C:\\Program Files\\Google\\Chrome\\Application\\..\\Evil\\x.exe",
                            NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.8 traversal out of Chrome dir rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\Users\\alice\\.ssh\\evil.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.9 vault .ssh exe rejected");

    rc = sg_launch_detached(&st, &req, now, L"\\\\server\\share\\app.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.10 UNC exe path rejected");

    rc = sg_launch_detached(&st, &req, now, L"\\\\.\\C:\\skydive_sandbox\\app.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.11 device path exe rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\app.exe:stream", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.12 ADS colon exe rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\app.exe.", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.13 trailing dot exe rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\run.bat", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.14 non-.exe script rejected");

    rc = sg_launch_detached(&st, &req, now, L"C:\\skydive_sandbox\\a\"b.exe", NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.15 embedded quote in exe_path rejected");

    rc = sg_launch_detached(&st, &req, now, SAFE_EXE, L"--flag\n--bad", true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_BAD_EXE && dec.verdict == SG_DENY_BAD_INPUT,
          "2.16 control char in args rejected");

    wmemset(huge_args, L'a', SG_LAUNCH_MAX_CMDLINE + 10);
    huge_args[SG_LAUNCH_MAX_CMDLINE + 10] = L'\0';
    rc = sg_launch_detached(&st, &req, now, SAFE_EXE, huge_args, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_CMDLINE_LONG,
          "2.17 oversized args rejected without truncation");

    /* Protected req->target_path denied even when exe_path is benign. */
    req.target_path = CMD_EXE;
    rc = sg_launch_detached(&st, &req, now, SAFE_EXE, NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "2.18 protected req->target_path still denied by safety_gate");
}

static void test_03_allowlist_and_dry_run(const wchar_t *self_exe)
{
    sg_control_state_t st;
    sg_request_t req;
    sg_decision_t dec;
    uint32_t pid = 777;
    int64_t now = 7000000LL;
    int rc;

    printf("\n== Group 3: GUI allowlist & dry_run ==\n");
    check(sg_is_allowlisted_gui_app(CHROME_EXE),
          "3.1 Chrome exact path allowlisted");
    check(sg_is_allowlisted_gui_app(EDGE_EXE),
          "3.2 Edge (x86) exact path allowlisted");
    check(!sg_is_allowlisted_gui_app(CMD_EXE),
          "3.3 cmd.exe NOT allowlisted");
    check(!sg_is_allowlisted_gui_app(L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe:ads"),
          "3.4 Chrome ADS NOT allowlisted");
    check(!sg_is_allowlisted_gui_app(L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe."),
          "3.5 Chrome trailing dot NOT allowlisted");
    check(!sg_is_allowlisted_gui_app(L"C:\\Program Files\\Other\\app.exe"),
          "3.6 arbitrary Program Files app NOT allowlisted");

    sg_control_init(&st, QPC_FREQ, ESC_MS);
    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);
    rc = sg_launch_detached(&st, &req, now, self_exe, L"--dry", true, &dec, &pid);
    check(rc == SG_LAUNCH_OK && dec.verdict == SG_ALLOW && pid == 0,
          "3.7 dry_run allowed safe self exe returns 0, pid=0");

    rc = sg_launch_detached(&st, &req, now, CHROME_EXE, L"--new-window", true, &dec, &pid);
    check(rc == SG_LAUNCH_OK && dec.verdict == SG_ALLOW && pid == 0,
          "3.8 dry_run allowed Chrome exact path returns 0, pid=0");

    req = make_launch_req(SG_ACT_SYSTEM_ADMIN, SG_SCOPE_APP, st.epoch, now);
    confirm_req(&req, 99);
    rc = sg_launch_detached(&st, &req, now, self_exe, NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_OK && dec.verdict == SG_ALLOW && dec.lane == SG_LANE_RED && pid == 0,
          "3.9 dry_run confirmed RED SYSTEM_ADMIN returns 0, pid=0");

    req = make_launch_req(SG_ACT_GUI_INPUT, SG_SCOPE_APP, st.epoch, now);
    req.from_untrusted_screen = true;
    rc = sg_launch_detached(&st, &req, now, CHROME_EXE, NULL, true, &dec, &pid);
    check(rc == SG_LAUNCH_ERR_DENIED && dec.verdict == SG_DENY_PROMPT_INJ && pid == 0,
          "3.10 allowlisted Chrome still denied on untrusted screen");
}

static void test_04_job_object_flags(void)
{
    void *job;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    DWORD needed = 0;
    DWORD flags;

    printf("\n== Group 4: breakaway Job Object flags ==\n");
    check(sg_create_ram_job_limit_breakaway(0) == NULL,
          "4.1 max_bytes=0 rejected (NULL)");

    job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    check(job != NULL, "4.2 sg_create_ram_job_limit_breakaway(100 MB) non-NULL");
    if (!job) return;

    memset(&info, 0, sizeof(info));
    check(QueryInformationJobObject((HANDLE)job, JobObjectExtendedLimitInformation,
                                    &info, sizeof(info), &needed) != 0,
          "4.3 QueryInformationJobObject succeeds");
    flags = info.BasicLimitInformation.LimitFlags;
    check((flags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) != 0,
          "4.4 JOB_OBJECT_LIMIT_PROCESS_MEMORY set");
    check((flags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) != 0,
          "4.5 JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE set");
    check((flags & JOB_OBJECT_LIMIT_BREAKAWAY_OK) != 0,
          "4.6 JOB_OBJECT_LIMIT_BREAKAWAY_OK set");
    check((flags & JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK) == 0,
          "4.7 JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK NOT set");
    check((uint64_t)info.ProcessMemoryLimit == SKYDIVE_MAX_RAM_BYTES,
          "4.8 ProcessMemoryLimit == 100 MB");
    check((flags & JOB_OBJECT_LIMIT_JOB_MEMORY) != 0 &&
          (uint64_t)info.JobMemoryLimit == SKYDIVE_MAX_RAM_BYTES,
          "4.9 aggregate job commit limit == 100 MB");

    sg_close_job(job);
}

static void test_05_live_breakaway_proof(const wchar_t *self_exe)
{
    char ev_ascii[64];
    wchar_t wev[64];
    wchar_t args[160];
    HANDLE ev;
    char buf[1024];
    DWORD host_exit = 999;
    int assigned = 0, parent_in_job = 0, launch_rc = -1, child_in_job = 1, stay_in_job = 0;
    unsigned int child_pid = 0, stay_pid = 0;
    unsigned long long parent_ram = 0;
    int parsed;
    HANDLE hChild = NULL, hStay = NULL;
    DWORD child_wait = WAIT_FAILED, child_exit = 999;
    DWORD stay_exit = STILL_ACTIVE;

    printf("\n== Group 5: live CREATE_BREAKAWAY_FROM_JOB proof ==\n");
    sprintf(ev_ascii, "Local\\skydive_rel_%lu", (unsigned long)GetCurrentProcessId());
    ascii_to_wide(ev_ascii, wev, 64);
    ev = CreateEventW(NULL, TRUE, FALSE, wev);
    check(ev != NULL, "5.1 created release event");
    if (!ev) return;

    if (swprintf(args, 160, L"--job-host %ls", wev) < 0) {
        CloseHandle(ev);
        check(false, "5.1b swprintf args failed");
        return;
    }
    args[159] = L'\0';
    check(run_capture_stdout(self_exe, args, buf, sizeof(buf), &host_exit),
          "5.2 --job-host subprocess ran");
    printf("      host_exit=%lu stdout=%s", (unsigned long)host_exit, buf);

    parsed = sscanf(buf,
                    "HOST assigned=%d parent_in_job=%d launch_rc=%d child_pid=%u "
                    "child_in_job=%d stay_pid=%u stay_in_job=%d parent_ram=%llu",
                    &assigned, &parent_in_job, &launch_rc, &child_pid,
                    &child_in_job, &stay_pid, &stay_in_job, &parent_ram);
    check(parsed == 8 && host_exit == 0, "5.3 parsed --job-host output cleanly");
    check(assigned == 1 && parent_in_job == 1,
          "5.4 parent assigned inside Job Object (inJob=TRUE)");
    check(launch_rc == SG_LAUNCH_OK && child_pid != 0,
          "5.5 sg_launch_detached spawned live child");
    check(child_in_job == 0,
          "5.6 detached child escaped Job Object (inJob=FALSE)");
    check(stay_pid != 0 && stay_in_job == 1,
          "5.7 non-breakaway control child stayed inside Job Object (inJob=TRUE)");
    check(parent_ram > 0 && parent_ram < SKYDIVE_MAX_RAM_BYTES,
          "5.8 parent RAM << 100 MB cap");

    printf("      NOTE: host RAM = %llu bytes (%.2f MB); cap = %llu bytes (%.2f MB)\n",
           parent_ram, (double)parent_ram / (1024.0 * 1024.0),
           (unsigned long long)SKYDIVE_MAX_RAM_BYTES,
           (double)SKYDIVE_MAX_RAM_BYTES / (1024.0 * 1024.0));

    /* After --job-host exited and closed its job handle, verify survival/kill. */
    if (child_pid != 0) {
        hChild = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                             FALSE, child_pid);
        check(hChild != NULL && WaitForSingleObject(hChild, 100) == WAIT_TIMEOUT,
              "5.9 detached child survived parent job close (KILL_ON_JOB_CLOSE)");
    } else {
        check(false, "5.9 detached child survived parent job close (KILL_ON_JOB_CLOSE)");
    }

    if (stay_pid != 0) {
        DWORD open_err = 0;
        hStay = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                            FALSE, stay_pid);
        if (hStay) {
            WaitForSingleObject(hStay, 2000);
            GetExitCodeProcess(hStay, &stay_exit);
            CloseHandle(hStay);
            check(stay_exit != STILL_ACTIVE,
                  "5.10 non-breakaway child terminated on parent job close");
        } else {
            open_err = GetLastError();
            check(open_err == ERROR_INVALID_PARAMETER,
                  "5.10 non-breakaway child already exited on parent job close");
        }
    } else {
        check(false, "5.10 non-breakaway child terminated on parent job close");
    }

    /* Release detached child and verify clean exit 0. */
    SetEvent(ev);
    if (hChild) {
        child_wait = WaitForSingleObject(hChild, 5000);
        GetExitCodeProcess(hChild, &child_exit);
        if (child_wait != WAIT_OBJECT_0) {
            HANDLE hKill = OpenProcess(PROCESS_TERMINATE, FALSE, child_pid);
            if (hKill) {
                TerminateProcess(hKill, 99);
                CloseHandle(hKill);
            }
        }
        CloseHandle(hChild);
    }
    CloseHandle(ev);
    check(child_wait == WAIT_OBJECT_0 && child_exit == 0,
          "5.11 detached child exited cleanly with code 0 after signal");
}

static void test_06_non_breakaway_job_fails_closed(const wchar_t *self_exe)
{
    char buf[512];
    DWORD host_exit = 999;
    int assigned = 0, in_job = 0, rc = -1;
    unsigned int pid = 999;
    int parsed;

    printf("\n== Group 6: non-breakaway parent job fails closed ==\n");
    check(run_capture_stdout(self_exe, L"--nobrk-host", buf, sizeof(buf), &host_exit),
          "6.1 --nobrk-host subprocess ran");
    printf("      host_exit=%lu stdout=%s", (unsigned long)host_exit, buf);

    parsed = sscanf(buf, "NOBRK assigned=%d in_job=%d rc=%d pid=%u",
                    &assigned, &in_job, &rc, &pid);
    check(parsed == 4 && host_exit == 0 && assigned == 1 && in_job == 1,
          "6.2 --nobrk-host inside non-breakaway job");
    check(rc == SG_LAUNCH_ERR_BREAKAWAY && pid == 0,
          "6.3 sg_launch_detached returned SG_LAUNCH_ERR_BREAKAWAY, pid=0");
}

int main(int argc, char **argv)
{
    wchar_t self_exe[SKYDIVE_MAX_PATH_WCHARS];
    size_t self_ram;

    if (argc == 3 && strcmp(argv[1], "--child-signal") == 0) {
        return mode_child_signal(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "--child-wait") == 0) {
        return mode_child_wait(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "--job-host") == 0) {
        return mode_job_host(argv[2]);
    }
    if (argc == 2 && strcmp(argv[1], "--nobrk-host") == 0) {
        return mode_nobrk_host();
    }

    if (!get_self_exe(self_exe, SKYDIVE_MAX_PATH_WCHARS)) {
        printf("[FAIL] 0.1 GetModuleFileNameW failed\n");
        return 1;
    }

    printf("Skydive-OS launcher tests (6 groups)\n");
    test_01_gate_denials_never_spawn(self_exe);
    test_02_path_and_args_validation();
    test_03_allowlist_and_dry_run(self_exe);
    test_04_job_object_flags();
    test_05_live_breakaway_proof(self_exe);
    test_06_non_breakaway_job_fails_closed(self_exe);

    self_ram = sg_get_process_ram_bytes();
    printf("\n      NOTE: test runner RAM = %llu bytes (%.2f MB); cap = %llu bytes (%.2f MB)\n",
           (unsigned long long)self_ram, (double)self_ram / (1024.0 * 1024.0),
           (unsigned long long)SKYDIVE_MAX_RAM_BYTES,
           (double)SKYDIVE_MAX_RAM_BYTES / (1024.0 * 1024.0));
    check(self_ram > 0 && self_ram < SKYDIVE_MAX_RAM_BYTES,
          "7.1 test runner RAM < 100 MB cap");

    printf("\n=== SUMMARY: %d tests, %d passed, %d failed (6/6 groups covered) ===\n",
           g_total, g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
