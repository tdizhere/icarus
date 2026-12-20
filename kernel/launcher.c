#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <wchar.h>
#include <wctype.h>
#include <string.h>

#include "launcher.h"

/* Zero dynamic memory allocation throughout this translation unit. */

static sg_decision_t sg_launch_decide(sg_verdict_t verdict,
                                      sg_lane_t    lane,
                                      const char  *reason)
{
    sg_decision_t d;
    d.verdict = verdict;
    d.lane = lane;
    d.use_recycle_bin = false;
    d.reason = reason;
    return d;
}

static bool sg_has_bad_ctrl_chars(const wchar_t *s, bool reject_quote)
{
    size_t i;
    if (!s) return true;
    for (i = 0; s[i] != L'\0'; ++i) {
        wchar_t c = s[i];
        if (c < 0x20 || c == 0x7F) return true;
        if (reject_quote && c == L'"') return true;
    }
    return false;
}

static bool sg_exe_has_ads_colon(const wchar_t *p)
{
    size_t i;
    if (!p) return true;
    for (i = 0; p[i] != L'\0'; ++i) {
        if (p[i] == L':') {
            if (i != 1) return true;
            if (!iswalpha((wint_t)p[0])) return true;
            if (p[2] != L'\\' && p[2] != L'/') return true;
        }
    }
    return false;
}

static bool sg_normalize_exe(const wchar_t *in, wchar_t *out, size_t out_chars)
{
    size_t i, j = 0, len;
    if (!in || !out || out_chars < 6) return false;
    len = wcslen(in);
    if (len < 5 || len >= out_chars) return false;
    for (i = 0; i < len; ++i) {
        wchar_t c = in[i];
        if (c == L'/') c = L'\\';
        c = (wchar_t)towlower((wint_t)c);
        if (c == L'\\' && j > 0 && out[j - 1] == L'\\') continue;
        if (j + 1 >= out_chars) return false;
        out[j++] = c;
    }
    out[j] = L'\0';
    return j >= 5;
}

static bool sg_has_exe_suffix(const wchar_t *norm)
{
    size_t len;
    if (!norm) return false;
    len = wcslen(norm);
    if (len < 5) return false;
    if (norm[len - 1] == L'.' || norm[len - 1] == L' ') return false;
    return wcscmp(norm + (len - 4), L".exe") == 0;
}

static bool sg_is_drive_abs_path(const wchar_t *norm)
{
    if (!norm || wcslen(norm) < 5) return false;
    return (norm[0] >= L'a' && norm[0] <= L'z') &&
           norm[1] == L':' &&
           norm[2] == L'\\';
}

static bool sg_build_cmdline(const wchar_t *exe_path,
                             const wchar_t *args,
                             wchar_t       *out_buf,
                             size_t         out_chars)
{
    size_t exe_len, args_len = 0, pos = 0, rem;
    if (!exe_path || !out_buf || out_chars < 4) return false;
    exe_len = wcslen(exe_path);
    if (exe_len == 0 || exe_len >= out_chars - 2) return false;

    out_buf[pos++] = L'"';
    memcpy(out_buf + pos, exe_path, exe_len * sizeof(wchar_t));
    pos += exe_len;
    out_buf[pos++] = L'"';

    if (args && args[0] != L'\0') {
        args_len = wcslen(args);
        rem = out_chars - pos;
        if (rem <= 1 || args_len >= rem - 1) return false;
        out_buf[pos++] = L' ';
        memcpy(out_buf + pos, args, args_len * sizeof(wchar_t));
        pos += args_len;
    }

    if (pos >= out_chars) return false;
    out_buf[pos] = L'\0';
    return true;
}

/* ---------- public API ---------- */

void *sg_create_ram_job_limit_breakaway(uint64_t max_bytes)
{
    HANDLE h;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;

    if (max_bytes == 0 || max_bytes > (uint64_t)(~(SIZE_T)0)) {
        return NULL;
    }

    h = CreateJobObjectW(NULL, NULL);
    if (!h) {
        return NULL;
    }

    memset(&info, 0, sizeof(info));
    /*
     * KILL_ON_JOB_CLOSE terminates only processes still assigned to this job
     * (Skydive-OS and any non-breakaway helper children). Processes launched
     * with CREATE_BREAKAWAY_FROM_JOB escape the job and survive handle close.
     * SILENT_BREAKAWAY_OK is intentionally omitted so ordinary children remain
     * bounded by ProcessMemoryLimit.
     */
    info.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_PROCESS_MEMORY |
        JOB_OBJECT_LIMIT_JOB_MEMORY |
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_BREAKAWAY_OK;
    info.ProcessMemoryLimit = (SIZE_T)max_bytes;
    info.JobMemoryLimit = (SIZE_T)max_bytes;

    if (!SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(h);
        return NULL;
    }
    return (void *)h;
}

bool sg_is_allowlisted_gui_app(const wchar_t *canonical_exe_path)
{
    static const wchar_t *const k_allowlist[] = {
        L"c:\\program files\\google\\chrome\\application\\chrome.exe",
        L"c:\\program files (x86)\\google\\chrome\\application\\chrome.exe",
        L"c:\\program files\\microsoft\\edge\\application\\msedge.exe",
        L"c:\\program files (x86)\\microsoft\\edge\\application\\msedge.exe"
    };
    wchar_t norm[SKYDIVE_MAX_PATH_WCHARS];
    size_t i;

    if (!canonical_exe_path) return false;
    if (sg_has_wildcard(canonical_exe_path)) return false;
    if (sg_has_bad_ctrl_chars(canonical_exe_path, true)) return false;
    if (sg_exe_has_ads_colon(canonical_exe_path)) return false;
    if (!sg_normalize_exe(canonical_exe_path, norm, SKYDIVE_MAX_PATH_WCHARS)) return false;
    if (!sg_is_drive_abs_path(norm)) return false;
    if (wcsstr(norm, L"\\..") != NULL) return false;
    if (!sg_has_exe_suffix(norm)) return false;

    for (i = 0; i < sizeof(k_allowlist) / sizeof(k_allowlist[0]); ++i) {
        if (wcscmp(norm, k_allowlist[i]) == 0) {
            return true;
        }
    }
    return false;
}

int sg_launch_detached(const sg_control_state_t *st,
                       const sg_request_t       *req,
                       int64_t                   now_qpc,
                       const wchar_t            *exe_path,
                       const wchar_t            *args,
                       bool                      dry_run,
                       sg_decision_t            *out_decision,
                       uint32_t                 *out_pid)
{
    sg_decision_t dec;
    wchar_t canon[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t long_exe[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t norm[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t cmdline[SG_LAUNCH_MAX_CMDLINE];
    const wchar_t *final_exe;
    DWORD long_len;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    if (out_pid) *out_pid = 0;

    /* 1. Fail-closed safety_gate evaluation FIRST. */
    dec = sg_evaluate(st, req, now_qpc);
    if (out_decision) *out_decision = dec;
    if (dec.verdict != SG_ALLOW || !req) {
        return SG_LAUNCH_ERR_DENIED;
    }

    /* 2. Reject untrusted screen escalation even if caller passed a GREEN action. */
    if (req->from_untrusted_screen) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_PROMPT_INJ, dec.lane, "prompt_injection");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    /* 3. Enforce action and scope match for process spawning. */
    if ((req->action != SG_ACT_GUI_INPUT && req->action != SG_ACT_SYSTEM_ADMIN) ||
        req->declared_scope != SG_SCOPE_APP) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_SCOPE_MISMATCH, dec.lane, "launch_scope_mismatch");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    /* 4. Validate executable path syntax before canonicalization. */
    if (!exe_path || exe_path[0] == L'\0') {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "bad_exe_path");
        }
        return SG_LAUNCH_ERR_BAD_EXE;
    }

    {
        size_t raw_len = wcslen(exe_path);
        if (raw_len >= SKYDIVE_MAX_PATH_WCHARS ||
            sg_has_bad_ctrl_chars(exe_path, true) ||
            exe_path[raw_len - 1] == L'.' ||
            exe_path[raw_len - 1] == L' ') {
            if (out_decision) {
                *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "bad_exe_path");
            }
            return SG_LAUNCH_ERR_BAD_EXE;
        }
    }

    if (sg_has_wildcard(exe_path)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_WILDCARD, dec.lane, "exe_wildcard");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    if (sg_exe_has_ads_colon(exe_path)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_ads_denied");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    if (!sg_canonicalize_path(exe_path, canon, SKYDIVE_MAX_PATH_WCHARS)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_canonicalize_failed");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    /* Expand existing 8.3 short names to defeat short-name denylist bypasses. */
    final_exe = canon;
    long_len = GetLongPathNameW(canon, long_exe, SKYDIVE_MAX_PATH_WCHARS);
    if (long_len > 0) {
        if (long_len >= SKYDIVE_MAX_PATH_WCHARS) {
            if (out_decision) {
                *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_long_path_overflow");
            }
            return SG_LAUNCH_ERR_DENIED;
        }
        final_exe = long_exe;
    } else {
        DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            if (out_decision) {
                *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_long_path_failed");
            }
            return SG_LAUNCH_ERR_DENIED;
        }
        if (!dry_run) {
            if (out_decision) {
                *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "exe_not_found");
            }
            return SG_LAUNCH_ERR_SPAWN_FAILED;
        }
    }

    /* Re-validate resolved path strictly (no ADS, UNC, traversal, trailing dot/space, non-.exe). */
    if (sg_has_wildcard(final_exe)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_WILDCARD, dec.lane, "exe_wildcard");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    if (sg_exe_has_ads_colon(final_exe) ||
        !sg_normalize_exe(final_exe, norm, SKYDIVE_MAX_PATH_WCHARS) ||
        !sg_is_drive_abs_path(norm) ||
        wcsstr(norm, L"\\..") != NULL) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_protected");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    if (!sg_has_exe_suffix(norm)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "exe_extension_denied");
        }
        return SG_LAUNCH_ERR_BAD_EXE;
    }

    if (sg_is_protected_path(final_exe) && !sg_is_allowlisted_gui_app(final_exe)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_PROTECTED, dec.lane, "exe_protected");
        }
        return SG_LAUNCH_ERR_DENIED;
    }

    /* 5. Validate optional args and assemble bounded command line without truncation. */
    if (args && sg_has_bad_ctrl_chars(args, false)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "bad_args");
        }
        return SG_LAUNCH_ERR_BAD_EXE;
    }

    if (!sg_build_cmdline(final_exe, args, cmdline, SG_LAUNCH_MAX_CMDLINE)) {
        if (out_decision) {
            *out_decision = sg_launch_decide(SG_DENY_BAD_INPUT, dec.lane, "cmdline_too_long");
        }
        return SG_LAUNCH_ERR_CMDLINE_LONG;
    }

    if (out_decision) *out_decision = dec;
    if (dry_run) {
        return SG_LAUNCH_OK;
    }

    /*
     * 6. Spawn detached child directly via CreateProcessW (no shell, no handle
     * inheritance). DETACHED_PROCESS + STARTF_USESTDHANDLES with NULL handles
     * prevents console children from keeping parent redirected pipes open
     * (GUI apps ignore DETACHED_PROCESS and open their window normally).
     */
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL;
    si.hStdOutput = NULL;
    si.hStdError = NULL;
    memset(&pi, 0, sizeof(pi));

    if (!CreateProcessW(final_exe,
                        cmdline,
                        NULL,
                        NULL,
                        FALSE,
                        CREATE_BREAKAWAY_FROM_JOB | DETACHED_PROCESS,
                        NULL,
                        NULL,
                        &si,
                        &pi)) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            BOOL in_any_job = FALSE;
            if (IsProcessInJob(GetCurrentProcess(), NULL, &in_any_job) && !in_any_job) {
                /* Safe fallback when caller is not inside any Job Object. */
                memset(&pi, 0, sizeof(pi));
                if (!CreateProcessW(final_exe,
                                    cmdline,
                                    NULL,
                                    NULL,
                                    FALSE,
                                    DETACHED_PROCESS,
                                    NULL,
                                    NULL,
                                    &si,
                                    &pi)) {
                    return SG_LAUNCH_ERR_SPAWN_FAILED;
                }
            } else {
                return SG_LAUNCH_ERR_BREAKAWAY;
            }
        } else {
            return SG_LAUNCH_ERR_SPAWN_FAILED;
        }
    }

    if (out_pid) *out_pid = (uint32_t)pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return SG_LAUNCH_OK;
}
