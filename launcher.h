#ifndef SKYDIVE_LAUNCHER_H
#define SKYDIVE_LAUNCHER_H

#include <stdbool.h>
#include <stdint.h>
#include "safety_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SG_LAUNCH_MAX_CMDLINE 2048

typedef enum {
    SG_LAUNCH_OK               = 0,
    SG_LAUNCH_ERR_DENIED       = 1, /* safety_gate or launcher policy denied */
    SG_LAUNCH_ERR_BAD_EXE      = 2, /* NULL/empty/non-.exe/invalid exe or args */
    SG_LAUNCH_ERR_CMDLINE_LONG = 3, /* quoted exe + args exceeds fixed buffer */
    SG_LAUNCH_ERR_BREAKAWAY    = 4, /* parent job denies CREATE_BREAKAWAY_FROM_JOB */
    SG_LAUNCH_ERR_SPAWN_FAILED = 5  /* CreateProcessW failed */
} sg_launch_status_t;

/*
 * Creates a Win32 Job Object capping Skydive-OS agent memory at max_bytes with:
 *   JOB_OBJECT_LIMIT_PROCESS_MEMORY |
 *   JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
 *   JOB_OBJECT_LIMIT_BREAKAWAY_OK
 *
 * KILL_ON_JOB_CLOSE note:
 *   Closing the last handle to this Job Object terminates ONLY processes that
 *   remain inside the job (the Skydive-OS agent itself and any non-breakaway
 *   helper children). User apps launched through sg_launch_detached() with
 *   CREATE_BREAKAWAY_FROM_JOB leave the job and continue running independently
 *   even after Skydive-OS exits or the job handle is closed.
 *
 * SILENT_BREAKAWAY_OK is intentionally NOT set so ordinary subprocesses stay
 * strictly capped inside max_bytes unless explicitly detached.
 *
 * Returns HANDLE as void*, or NULL if max_bytes is invalid or Win32 fails.
 */
void *sg_create_ram_job_limit_breakaway(uint64_t max_bytes);

/*
 * Exact-match check against a narrow built-in allowlist of benign GUI user
 * applications installed under Program Files (Chrome, Edge).
 * Never allowlists Windows/System32, shells (cmd/powershell), vaults,
 * wildcards, UNC/ADS paths, traversal segments, or arbitrary Program Files apps.
 */
bool sg_is_allowlisted_gui_app(const wchar_t *canonical_exe_path);

/*
 * Zero-heap fail-closed launcher that detaches approved user apps from
 * Skydive-OS's 100 MB Job Object.
 *
 * Policy & safety contract:
 *  - Calls sg_evaluate(st, req, now_qpc) FIRST and fails closed on any deny.
 *  - Rejects from_untrusted_screen unconditionally (even on GREEN actions).
 *  - Accepts only SG_ACT_GUI_INPUT (YELLOW) or confirmed SG_ACT_SYSTEM_ADMIN
 *    (RED, intent_id-bound), with declared_scope == SG_SCOPE_APP.
 *  - Validates exe_path strictly: rejects NULL/empty, wildcards, control chars,
 *    embedded quotes, UNC/device prefixes, NTFS ADS colons, traversal, trailing
 *    dot/space, and non-.exe extensions. Canonicalizes via GetFullPathNameW and
 *    expands existing 8.3 names via GetLongPathNameW prior to policy checks.
 *  - Rejects sg_is_protected_path(exe) unless it matches
 *    sg_is_allowlisted_gui_app(exe). Does not weaken safety_gate.c.
 *  - Rejects control chars in args and fails without truncation if the quoted
 *    command line exceeds SG_LAUNCH_MAX_CMDLINE wide characters.
 *  - When dry_run == true, validates everything and returns SG_LAUNCH_OK (0)
 *    with *out_pid = 0 without spawning.
 *  - When dry_run == false, spawns directly via CreateProcessW with
 *    lpApplicationName set to the validated executable path,
 *    bInheritHandles = FALSE, STARTF_USESTDHANDLES with NULL std handles, and
 *    CREATE_BREAKAWAY_FROM_JOB | DETACHED_PROCESS (so detached console apps
 *    cannot keep parent redirected pipes open; GUI apps ignore DETACHED_PROCESS).
 *    If ERROR_ACCESS_DENIED occurs, checks IsProcessInJob(self, NULL, &in_job):
 *      - if NOT in any job: retries safely with DETACHED_PROCESS only.
 *      - if IN a job that denies breakaway (or query fails): returns
 *        SG_LAUNCH_ERR_BREAKAWAY rather than silently trapping the child app
 *        inside the 100 MB agent cap.
 */
int sg_launch_detached(const sg_control_state_t *st,
                       const sg_request_t       *req,
                       int64_t                   now_qpc,
                       const wchar_t            *exe_path,
                       const wchar_t            *args,
                       bool                      dry_run,
                       sg_decision_t            *out_decision,
                       uint32_t                 *out_pid);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_LAUNCHER_H */
