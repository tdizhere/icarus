#include <wchar.h>
#include <wctype.h>
#include <string.h>

#include "allowlist.h"

/* ---------- static helpers (stack-only, fail-closed) ---------- */

static void al_set_decision(sg_decision_t *d, sg_verdict_t verdict,
                            sg_lane_t lane, const char *reason)
{
    d->verdict = verdict;
    d->lane = lane;
    d->use_recycle_bin = false;
    d->reason = reason;
}

static bool al_is_sep(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

/* Lowercase, '/' -> '\\', collapse repeated separators. Fixed stack output. */
static bool al_normalize(const wchar_t *in, wchar_t *out, size_t out_chars)
{
    size_t i, j = 0, len;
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
    while (j > 3 && out[j - 1] == L'\\') --j;
    out[j] = L'\0';
    return j > 0;
}

/* Strict descendant: normalized target starts with prefix + separator. */
static bool al_strict_child(const wchar_t *target_norm, const wchar_t *prefix_norm)
{
    size_t plen;
    if (!target_norm || !prefix_norm) return false;
    plen = wcslen(prefix_norm);
    if (plen == 0) return false;
    if (wcsncmp(target_norm, prefix_norm, plen) != 0) return false;
    return target_norm[plen] == L'\\' && target_norm[plen + 1] != L'\0';
}

static bool al_copy_path(wchar_t *dst, size_t dst_chars, const wchar_t *src)
{
    size_t len, i;
    if (!dst || !src || dst_chars < 2) return false;
    len = wcslen(src);
    if (len == 0 || len >= dst_chars) return false;
    for (i = 0; i <= len; ++i) dst[i] = src[i];
    return true;
}

/* ---------- public API ---------- */

void al_config_init(al_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = false;
    cfg->prefix_count = 0;
}

bool al_add_sandbox_prefix(al_config_t *cfg, const wchar_t *prefix)
{
    wchar_t canon[AL_MAX_PREFIX_CHARS];
    wchar_t norm[AL_MAX_PREFIX_CHARS];
    wchar_t existing_norm[AL_MAX_PREFIX_CHARS];
    size_t len, i;

    if (!cfg || !prefix || prefix[0] == L'\0') return false;
    if (cfg->prefix_count >= AL_MAX_PREFIXES) return false;
    if (sg_has_wildcard(prefix)) return false;
    if (!sg_canonicalize_path(prefix, canon, AL_MAX_PREFIX_CHARS)) return false;

    len = wcslen(canon);
    while (len > 3 && al_is_sep(canon[len - 1])) {
        canon[--len] = L'\0';
    }
    /* Reject drive roots (C:\ or C:) and non-absolute/device prefixes. */
    if (len <= 3) return false;
    if (!iswalpha((wint_t)canon[0]) || canon[1] != L':') return false;
    if (canon[0] == L'\\' || canon[0] == L'/') return false;
    if (!al_normalize(canon, norm, AL_MAX_PREFIX_CHARS)) return false;
    if (norm[0] == L'\\') return false;

    /* Reject system, vault, credential, and other protected prefixes. */
    if (sg_is_protected_path(canon)) return false;

    for (i = 0; i < cfg->prefix_count; ++i) {
        if (al_normalize(cfg->prefixes[i], existing_norm, AL_MAX_PREFIX_CHARS)) {
            if (wcscmp(norm, existing_norm) == 0) return false;
        }
    }
    if (!al_copy_path(cfg->prefixes[cfg->prefix_count], AL_MAX_PREFIX_CHARS, canon))
        return false;
    ++cfg->prefix_count;
    return true;
}

bool al_target_in_sandbox(const al_config_t *cfg, const wchar_t *target_path)
{
    wchar_t canon[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t target_norm[SKYDIVE_MAX_PATH_WCHARS];
    wchar_t prefix_norm[AL_MAX_PREFIX_CHARS];
    size_t i;

    if (!cfg || cfg->prefix_count == 0) return false;
    if (cfg->prefix_count > AL_MAX_PREFIXES) return false;
    if (!target_path || target_path[0] == L'\0') return false;
    if (sg_has_wildcard(target_path)) return false;
    if (!sg_canonicalize_path(target_path, canon, SKYDIVE_MAX_PATH_WCHARS))
        return false;
    if (canon[0] == L'\\') return false;
    if (sg_is_protected_path(canon)) return false;
    if (!al_normalize(canon, target_norm, SKYDIVE_MAX_PATH_WCHARS)) return false;

    for (i = 0; i < cfg->prefix_count; ++i) {
        if (!al_normalize(cfg->prefixes[i], prefix_norm, AL_MAX_PREFIX_CHARS))
            continue;
        if (al_strict_child(target_norm, prefix_norm)) return true;
    }
    return false;
}

al_result_t al_evaluate(const al_config_t      *cfg,
                        const sg_control_state_t *st,
                        const sg_request_t       *req,
                        int64_t                   now_qpc)
{
    al_result_t res;
    sg_decision_t base;
    sg_lane_t lane;
    sg_request_t confirmed;
    sg_decision_t recheck;

    res.decision.verdict = SG_DENY_BAD_INPUT;
    res.decision.lane = SG_LANE_RED;
    res.decision.use_recycle_bin = false;
    res.decision.reason = "bad_input";
    res.outcome = AL_RESULT_BLOCKED;
    res.allowlist_used = false;

    if (!st || !req) {
        res.decision = sg_evaluate(st, req, now_qpc);
        return res;
    }

    /* Every hard block from safety_gate runs first, unchanged. */
    base = sg_evaluate(st, req, now_qpc);
    res.decision = base;
    lane = sg_classify_lane(req->action);

    if (base.verdict != SG_DENY_UNCONFIRMED) {
        if (base.verdict == SG_ALLOW) {
            res.outcome = AL_RESULT_ALLOWED;
        } else {
            res.outcome = AL_RESULT_BLOCKED;
        }
        return res;
    }

    /* Default behavior when allowlist is off: draft-and-pause. */
    res.outcome = AL_RESULT_DRAFT_AND_PAUSE;
    if (!cfg || !cfg->enabled) return res;

    /* Only explicit single-target delete actions are ever allowlistable. */
    if (req->action != SG_ACT_DELETE_FILE &&
        req->action != SG_ACT_DELETE_FOLDER)
        return res;

    if (req->action == SG_ACT_DELETE_FILE) {
        if (req->declared_scope != SG_SCOPE_FILE || req->target_is_dir)
            return res;
    } else {
        if (req->declared_scope != SG_SCOPE_FOLDER) return res;
        if (!req->target_is_dir) {
            al_set_decision(&res.decision, SG_DENY_SCOPE_MISMATCH, lane,
                            "scope_mismatch");
            res.outcome = AL_RESULT_BLOCKED;
            return res;
        }
    }

    if (!req->target_path || req->intent_id == 0) return res;

    /* Strictly inside an explicit, non-protected sandbox folder prefix. */
    if (!al_target_in_sandbox(cfg, req->target_path)) return res;

    /*
     * Synthesize the intent_id-bound confirm ONLY for this local delete, then
     * re-run the full gate so all checks stay enforced end-to-end.
     */
    confirmed = *req;
    confirmed.user_confirmed = true;
    confirmed.confirm_intent_id = req->intent_id;
    recheck = sg_evaluate(st, &confirmed, now_qpc);
    if (recheck.verdict != SG_ALLOW ||
        recheck.lane != SG_LANE_RED ||
        !recheck.use_recycle_bin) {
        res.outcome = AL_RESULT_BLOCKED;
        return res;
    }

    res.decision = recheck;
    res.outcome = AL_RESULT_ALLOWLISTED;
    res.allowlist_used = true;
    return res;
}
