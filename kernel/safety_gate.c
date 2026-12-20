#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <wchar.h>
#include <wctype.h>
#include <string.h>

#include "safety_gate.h"

/* ---------- static helpers (zero heap, fail-closed) ---------- */

static sg_decision_t sg_decide(sg_verdict_t verdict, sg_lane_t lane, const char *reason)
{
    sg_decision_t d;
    d.verdict = verdict;
    d.lane = lane;
    d.use_recycle_bin = false;
    d.reason = reason;
    return d;
}

static bool sg_is_sep(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

static bool sg_has_ads_colon(const wchar_t *p)
{
    size_t i;
    if (!p) return true;
    for (i = 0; p[i] != L'\0'; ++i) {
        if (p[i] == L':') {
            if (i != 1) return true;
            if (!iswalpha((wint_t)p[0])) return true;
            if (p[2] != L'\0' && p[2] != L'\\' && p[2] != L'/') return true;
        }
    }
    return false;
}

/* Lowercase, '/' -> '\\', collapse duplicate separators into fixed stack buffer. */
static bool sg_normalize_path(const wchar_t *in, wchar_t *out, size_t out_chars)
{
    size_t i, j = 0;
    size_t len;
    if (!in || !out || out_chars < 2) return false;
    len = wcslen(in);
    if (len == 0 || len >= out_chars) return false;
    for (i = 0; i < len; ++i) {
        wchar_t c = in[i];
        if (c == L'/') c = L'\\';
        c = (wchar_t)towlower((wint_t)c);
        if (c == L'\\' && j > 0 && out[j - 1] == L'\\') continue;
        if (j + 1 >= out_chars) return false;
        out[j++] = c;
    }
    out[j] = L'\0';
    return j > 0;
}

static bool sg_prefix_boundary(const wchar_t *s, const wchar_t *prefix)
{
    size_t n = wcslen(prefix);
    if (wcsncmp(s, prefix, n) != 0) return false;
    return s[n] == L'\0' || s[n] == L'\\';
}

/* Find token occurrence whose following char is end-of-string or backslash. */
static bool sg_contains_token(const wchar_t *s, const wchar_t *token)
{
    size_t tlen = wcslen(token);
    const wchar_t *p = s;
    while ((p = wcsstr(p, token)) != NULL) {
        wchar_t after = p[tlen];
        if (after == L'\0' || after == L'\\') return true;
        p += tlen;
    }
    return false;
}

/* X:\Windows or X:\System32 (exact or deeper), any drive letter. */
static bool sg_is_drive_system_path(const wchar_t *s)
{
    const wchar_t *rest;
    if (wcslen(s) < 3) return false;
    if (!iswalpha((wint_t)s[0]) || s[1] != L':' || s[2] != L'\\') return false;
    rest = s + 3;
    if (wcsncmp(rest, L"windows", 7) == 0 &&
        (rest[7] == L'\0' || rest[7] == L'\\')) return true;
    if (wcsncmp(rest, L"system32", 8) == 0 &&
        (rest[8] == L'\0' || rest[8] == L'\\')) return true;
    return false;
}

/* Exact profile root X:\Users\<single segment> (optional trailing slash). */
static bool sg_is_profile_root(const wchar_t *s)
{
    const wchar_t *name;
    size_t i;
    if (wcslen(s) < 10) return false;
    if (!iswalpha((wint_t)s[0]) || s[1] != L':' || s[2] != L'\\') return false;
    if (wcsncmp(s + 3, L"users\\", 6) != 0) return false;
    name = s + 9;
    if (name[0] == L'\0') return false;
    for (i = 0; name[i] != L'\0'; ++i) {
        if (name[i] == L'\\') return name[i + 1] == L'\0';
    }
    return true;
}

/* ---------- control state ---------- */

void sg_control_init(sg_control_state_t *st, int64_t qpc_freq, int64_t double_esc_ms)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->qpc_freq = qpc_freq;
    st->double_esc_ms = double_esc_ms > 0 ? double_esc_ms : 500;
}

void sg_on_human_input(sg_control_state_t *st)
{
    if (!st) return;
    InterlockedExchange((volatile LONG *)&st->human_preempt, 1);
    InterlockedIncrement64((volatile LONG64 *)&st->epoch);
}

bool sg_on_escape_key(sg_control_state_t *st, int64_t now_qpc)
{
    int64_t prev, window_ms, freq;
    bool trigger = false;
    if (!st) return false;
    prev = (int64_t)InterlockedExchange64((volatile LONG64 *)&st->last_esc_qpc,
                                         (LONG64)now_qpc);
    window_ms = st->double_esc_ms > 0 ? st->double_esc_ms : 500;
    freq = st->qpc_freq > 0 ? st->qpc_freq : 10000000;
    if (prev > 0 && now_qpc >= prev) {
        double elapsed_ms = ((double)(now_qpc - prev) * 1000.0) / (double)freq;
        if (elapsed_ms <= (double)window_ms) trigger = true;
    }
    if (trigger) {
        InterlockedExchange((volatile LONG *)&st->kill_active, 1);
        InterlockedIncrement64((volatile LONG64 *)&st->epoch);
        return true;
    }
    return false;
}

void sg_control_reset(sg_control_state_t *st)
{
    if (!st) return;
    InterlockedExchange64((volatile LONG64 *)&st->epoch, 0);
    InterlockedExchange((volatile LONG *)&st->kill_active, 0);
    InterlockedExchange((volatile LONG *)&st->human_preempt, 0);
    InterlockedExchange64((volatile LONG64 *)&st->last_esc_qpc, 0);
}

/* ---------- lane + path gate ---------- */

sg_lane_t sg_classify_lane(sg_action_t action)
{
    switch (action) {
    case SG_ACT_READ_ONLY:
    case SG_ACT_FOCUS_OR_HUD:
        return SG_LANE_GREEN;
    case SG_ACT_EDIT_FILE:
    case SG_ACT_GUI_INPUT:
        return SG_LANE_YELLOW;
    case SG_ACT_DELETE_FILE:
    case SG_ACT_DELETE_FOLDER:
    case SG_ACT_BULK_OP:
    case SG_ACT_OUTBOUND_SEND:
    case SG_ACT_FINANCIAL:
    case SG_ACT_SYSTEM_ADMIN:
    case SG_ACT_CONFIRMED_GUI_INPUT:
        return SG_LANE_RED;
    default:
        return SG_LANE_RED;
    }
}

bool sg_has_wildcard(const wchar_t *path)
{
    if (!path) return false;
    for (; *path != L'\0'; ++path) {
        if (*path == L'*' || *path == L'?') return true;
    }
    return false;
}

bool sg_canonicalize_path(const wchar_t *in_path, wchar_t *out_buf, size_t out_chars)
{
    DWORD needed;
    size_t i;
    if (!in_path || !out_buf || out_chars < 2) return false;
    if (out_chars > (size_t)0xFFFFFFFFu) return false;
    if (in_path[0] == L'\0') return false;
    if (sg_has_wildcard(in_path)) return false;
    /* Reject UNC / device paths ("\\\\", "//", mixed). */
    if (sg_is_sep(in_path[0]) && sg_is_sep(in_path[1])) return false;
    needed = GetFullPathNameW(in_path, (DWORD)out_chars, out_buf, NULL);
    if (needed == 0 || (size_t)needed >= out_chars) {
        out_buf[0] = L'\0';
        return false;
    }
    for (i = 0; i < (size_t)needed && out_buf[i] != L'\0'; ++i) {
        if (out_buf[i] == L'/') out_buf[i] = L'\\';
    }
    return true;
}

bool sg_is_protected_path(const wchar_t *canonical_path)
{
    wchar_t norm[SKYDIVE_MAX_PATH_WCHARS];
    size_t len;

    if (!canonical_path) return true;
    if (!sg_normalize_path(canonical_path, norm, SKYDIVE_MAX_PATH_WCHARS)) return true;
    len = wcslen(norm);
    if (len == 0 || len <= 3) return true;          /* drive roots like C: or C:\ */
    if (norm[0] == L'\\') return true;              /* UNC / root-relative */
    if (sg_has_ads_colon(norm)) return true;        /* alternate data stream */
    if (wcsstr(norm, L"\\..") != NULL) return true; /* parent traversal */

    /* System prefixes (boundary-checked). */
    if (sg_prefix_boundary(norm, L"c:\\windows")) return true;
    if (sg_prefix_boundary(norm, L"c:\\program files")) return true;
    if (sg_prefix_boundary(norm, L"c:\\program files (x86)")) return true;
    if (sg_prefix_boundary(norm, L"c:\\programdata")) return true;
    if (sg_is_drive_system_path(norm)) return true;
    if (sg_is_profile_root(norm)) return true;

    /* Vaults, system dirs, browser profiles (component boundaries). */
    if (sg_contains_token(norm, L"\\system32")) return true;
    if (sg_contains_token(norm, L"\\syswow64")) return true;
    if (sg_contains_token(norm, L"\\.ssh")) return true;
    if (sg_contains_token(norm, L"\\.gnupg")) return true;
    if (sg_contains_token(norm, L"\\.aws")) return true;
    if (sg_contains_token(norm, L"\\.config")) return true;
    if (sg_contains_token(norm, L"\\appdata\\local\\google\\chrome\\user data")) return true;
    if (sg_contains_token(norm, L"\\appdata\\local\\microsoft\\edge\\user data")) return true;

    /* Sensitive files / folders (substring). */
    if (wcsstr(norm, L"\\credential") != NULL) return true;
    if (wcsstr(norm, L"\\ntuser.dat") != NULL) return true;
    if (wcsstr(norm, L"\\pagefile.sys") != NULL) return true;
    if (wcsstr(norm, L"\\hiberfil.sys") != NULL) return true;
    if (wcsstr(norm, L"system volume information") != NULL) return true;
    if (wcsstr(norm, L"$recycle.bin") != NULL) return true;

    return false;
}

sg_decision_t sg_evaluate(const sg_control_state_t *st,
                          const sg_request_t       *req,
                          int64_t                   now_qpc)
{
    sg_lane_t lane;
    bool path_required;

    if (!st || !req || (unsigned int)req->action > (unsigned int)SG_ACT_CONFIRMED_GUI_INPUT ||
        st->qpc_freq <= 0) {
        return sg_decide(SG_DENY_BAD_INPUT,
                         req ? sg_classify_lane(req->action) : SG_LANE_RED,
                         "bad_input");
    }
    lane = sg_classify_lane(req->action);

    if (st->kill_active != 0)
        return sg_decide(SG_DENY_KILLSWITCH, lane, "killswitch_active");

    if (st->human_preempt != 0 && req->action != SG_ACT_READ_ONLY)
        return sg_decide(SG_DENY_PREEMPTED, lane, "human_preempt");

    if (req->issued_epoch != st->epoch)
        return sg_decide(SG_DENY_STALE_EPOCH, lane, "stale_epoch");

    if (st->qpc_freq > 0) {
        int64_t max_age_ms;
        uint64_t diff;
        double age_ms;
        if (now_qpc < req->issued_qpc)
            return sg_decide(SG_DENY_STALE_EPOCH, lane, "stale_qpc");
        max_age_ms = req->max_age_ms > 0 ? req->max_age_ms : 2000;
        diff = (uint64_t)now_qpc - (uint64_t)req->issued_qpc;
        age_ms = ((double)diff * 1000.0) / (double)st->qpc_freq;
        if (age_ms > (double)max_age_ms)
            return sg_decide(SG_DENY_STALE_EPOCH, lane, "stale_qpc");
    }

    if (req->from_untrusted_screen && lane != SG_LANE_GREEN)
        return sg_decide(SG_DENY_PROMPT_INJ, lane, "prompt_injection");

    path_required = (req->action == SG_ACT_EDIT_FILE ||
                     req->action == SG_ACT_DELETE_FILE ||
                     req->action == SG_ACT_DELETE_FOLDER);
    if (path_required && !req->target_path)
        return sg_decide(SG_DENY_BAD_INPUT, lane, "missing_target_path");

    if (req->target_path != NULL) {
        wchar_t canon[SKYDIVE_MAX_PATH_WCHARS];
        if (req->target_path[0] == L'\0')
            return sg_decide(SG_DENY_BAD_INPUT, lane, "empty_target_path");
        if (sg_has_wildcard(req->target_path))
            return sg_decide(SG_DENY_WILDCARD, lane, "wildcard");
        if (!sg_canonicalize_path(req->target_path, canon, SKYDIVE_MAX_PATH_WCHARS))
            return sg_decide(SG_DENY_PROTECTED, lane, "canonicalize_failed");
        if (canon[0] == L'\\' || sg_has_ads_colon(canon))
            return sg_decide(SG_DENY_PROTECTED, lane, "protected_path");
        if (sg_is_protected_path(canon))
            return sg_decide(SG_DENY_PROTECTED, lane, "protected_path");
    }

    if (req->action == SG_ACT_DELETE_FILE) {
        if (req->target_is_dir || req->declared_scope != SG_SCOPE_FILE)
            return sg_decide(SG_DENY_SCOPE_MISMATCH, lane, "scope_mismatch");
    }
    if (req->action == SG_ACT_DELETE_FOLDER) {
        if (req->declared_scope != SG_SCOPE_FOLDER)
            return sg_decide(SG_DENY_SCOPE_MISMATCH, lane, "scope_mismatch");
    }

    if (lane == SG_LANE_RED) {
        if (!req->user_confirmed || req->confirm_intent_id == 0 ||
            req->confirm_intent_id != req->intent_id)
            return sg_decide(SG_DENY_UNCONFIRMED, lane, "unconfirmed");
    }

    {
        sg_decision_t ok = sg_decide(SG_ALLOW, lane, "allowed");
        ok.use_recycle_bin = (req->action == SG_ACT_DELETE_FILE ||
                              req->action == SG_ACT_DELETE_FOLDER);
        return ok;
    }
}

/* ---------- Win32 job object RAM ceiling ---------- */

void *sg_create_ram_job_limit(uint64_t max_bytes)
{
    HANDLE h;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    if (max_bytes == 0 || max_bytes > (uint64_t)(~(SIZE_T)0)) return NULL;
    h = CreateJobObjectW(NULL, NULL);
    if (!h) return NULL;
    memset(&info, 0, sizeof(info));
    info.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    info.ProcessMemoryLimit = (SIZE_T)max_bytes;
    info.JobMemoryLimit = (SIZE_T)max_bytes;
    if (!SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(h);
        return NULL;
    }
    return (void *)h;
}

bool sg_assign_self_to_job(void *job_handle)
{
    if (!job_handle) return false;
    return AssignProcessToJobObject((HANDLE)job_handle, GetCurrentProcess()) != 0;
}

size_t sg_get_process_ram_bytes(void)
{
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof(pmc));
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return 0;
    return (size_t)pmc.WorkingSetSize;
}

void sg_close_job(void *job_handle)
{
    if (job_handle) CloseHandle((HANDLE)job_handle);
}

/* ---------- reversible delete wrapper ---------- */

int sg_safe_delete_file(const sg_control_state_t *st,
                        const sg_request_t       *req,
                        int64_t                   now_qpc,
                        bool                      dry_run,
                        sg_decision_t            *out_decision)
{
    sg_decision_t dec = sg_evaluate(st, req, now_qpc);
    wchar_t full[SKYDIVE_MAX_PATH_WCHARS + 2];
    SHFILEOPSTRUCTW op;
    size_t n;
    int rc;

    if (out_decision) *out_decision = dec;
    if (dec.verdict != SG_ALLOW || !req || req->action != SG_ACT_DELETE_FILE)
        return 1;
    if (dry_run) return 0;

    memset(full, 0, sizeof(full));
    if (!sg_canonicalize_path(req->target_path, full, SKYDIVE_MAX_PATH_WCHARS + 1))
        return 1;
    n = wcslen(full);
    if (n + 1 < (size_t)(SKYDIVE_MAX_PATH_WCHARS + 2)) full[n + 1] = L'\0';

    memset(&op, 0, sizeof(op));
    op.hwnd = NULL;
    op.wFunc = FO_DELETE;
    op.pFrom = full;
    op.pTo = NULL;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;

    rc = SHFileOperationW(&op);
    if (rc != 0) return rc;
    if (op.fAnyOperationsAborted) return 1;
    return 0;
}
