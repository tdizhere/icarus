#ifndef SKYDIVE_SAFETY_GATE_H
#define SKYDIVE_SAFETY_GATE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hard Iron Laws (SPEC.md) */
#define SKYDIVE_MAX_RAM_BYTES        (100ULL * 1024ULL * 1024ULL)  /* 100 MB */
#define SKYDIVE_MAX_VRAM_TARGET      (100ULL * 1024ULL * 1024ULL)  /* 100 MB */
#define SKYDIVE_MAX_VRAM_EMERGENCY   (500ULL * 1024ULL * 1024ULL)  /* 500 MB */
#define SKYDIVE_MAX_DISK_BYTES       (1024ULL * 1024ULL * 1024ULL) /* 1 GB   */
#define SKYDIVE_MAX_PATH_WCHARS      512
#define SKYDIVE_RING_CAPACITY        64

typedef enum {
    SG_LANE_GREEN  = 0, /* read, focus, HUD guide, dictate */
    SG_LANE_YELLOW = 1, /* reversible single-file draft/edit */
    SG_LANE_RED    = 2  /* delete, bulk, send, publish, pay, admin, registry */
} sg_lane_t;

typedef enum {
    SG_ACT_READ_ONLY      = 0,
    SG_ACT_FOCUS_OR_HUD   = 1,
    SG_ACT_EDIT_FILE      = 2,
    SG_ACT_DELETE_FILE    = 3, /* target must be a single file, Recycle Bin only */
    SG_ACT_DELETE_FOLDER  = 4, /* blocked unless explicit folder scope + confirm */
    SG_ACT_BULK_OP        = 5,
    SG_ACT_OUTBOUND_SEND  = 6, /* email / message / YouTube publish */
    SG_ACT_FINANCIAL      = 7,
    SG_ACT_SYSTEM_ADMIN   = 8, /* UAC / registry / firewall / shell exec */
    SG_ACT_GUI_INPUT      = 9,
    SG_ACT_CONFIRMED_GUI_INPUT = 10 /* arbitrary desktop input requires per-intent approval */
} sg_action_t;

typedef enum {
    SG_SCOPE_FILE   = 0,
    SG_SCOPE_FOLDER = 1,
    SG_SCOPE_APP    = 2,
    SG_SCOPE_NONE   = 3
} sg_scope_t;

typedef enum {
    SG_ALLOW             = 0,
    SG_DENY_KILLSWITCH   = 1,
    SG_DENY_PREEMPTED    = 2,
    SG_DENY_STALE_EPOCH  = 3,
    SG_DENY_PROTECTED    = 4, /* Windows/System32/Program Files/root/vaults */
    SG_DENY_WILDCARD     = 5,
    SG_DENY_SCOPE_MISMATCH = 6, /* e.g., folder target when scope is FILE */
    SG_DENY_UNCONFIRMED  = 7, /* RED lane missing matching intent_id confirm */
    SG_DENY_BAD_INPUT    = 8,
    SG_DENY_PROMPT_INJ   = 9  /* untrusted screen text trying privilege escalation */
} sg_verdict_t;

typedef struct {
    volatile int64_t epoch;          /* incremented on human input or kill-switch */
    volatile int32_t kill_active;    /* set to 1 on double-Escape */
    volatile int32_t human_preempt;  /* set to 1 on physical mouse/kbd override */
    int64_t          last_esc_qpc;   /* QPC tick of previous Escape press */
    int64_t          qpc_freq;       /* QueryPerformanceFrequency ticks/sec */
    int64_t          double_esc_ms;  /* threshold window, e.g. 500 ms */
} sg_control_state_t;

typedef struct {
    uint64_t       intent_id;
    int64_t        issued_epoch;
    int64_t        issued_qpc;       /* QPC monotonic tick ONLY (never wall-clock) */
    int64_t        max_age_ms;       /* <= 0 means default 2000 ms */
    sg_action_t    action;
    sg_scope_t     declared_scope;
    const wchar_t *target_path;      /* optional for non-path actions */
    bool           target_is_dir;    /* true if caller/FS reports directory */
    bool           from_untrusted_screen;
    uint64_t       confirm_intent_id;/* must equal intent_id for RED lane */
    bool           user_confirmed;
} sg_request_t;

typedef struct {
    sg_verdict_t verdict;
    sg_lane_t    lane;
    bool         use_recycle_bin;    /* always true for allowed DELETE_* */
    const char  *reason;             /* static ASCII literal, zero heap alloc */
} sg_decision_t;

/* Control state (QPC monotonic clock only — zero heap allocs) */
void sg_control_init(sg_control_state_t *st, int64_t qpc_freq, int64_t double_esc_ms);
void sg_on_human_input(sg_control_state_t *st);
bool sg_on_escape_key(sg_control_state_t *st, int64_t now_qpc); /* true if kill triggered */
void sg_control_reset(sg_control_state_t *st);

/* Fail-closed native safety gate (deterministic, zero heap, zero LLM) */
sg_lane_t     sg_classify_lane(sg_action_t action);
sg_decision_t sg_evaluate(const sg_control_state_t *st,
                          const sg_request_t       *req,
                          int64_t                   now_qpc);

/* Path canonicalizer & denylist (GetFullPathNameW on Win32; pure-string safe tests) */
bool sg_canonicalize_path(const wchar_t *in_path, wchar_t *out_buf, size_t out_chars);
bool sg_has_wildcard(const wchar_t *path);
bool sg_is_protected_path(const wchar_t *canonical_path);

/* Win32 Job Object hard memory ceiling (returns HANDLE as void*, NULL on failure) */
void  *sg_create_ram_job_limit(uint64_t max_bytes);
bool   sg_assign_self_to_job(void *job_handle);
size_t sg_get_process_ram_bytes(void);
void   sg_close_job(void *job_handle);

/* Reversible delete wrapper (SHFileOperationW + FOF_ALLOWUNDO on Win32; dry_run safe) */
int sg_safe_delete_file(const sg_control_state_t *st,
                        const sg_request_t       *req,
                        int64_t                   now_qpc,
                        bool                      dry_run,
                        sg_decision_t            *out_decision);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_SAFETY_GATE_H */
