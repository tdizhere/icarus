#include "risk_policy.h"

/* ASCII names only. Do not accept prefixes, suffixes or command arguments. */
static int name_equals(const wchar_t *value, const wchar_t *name)
{
    size_t i;
    if (!value) return 0;
    for (i = 0; name[i]; ++i) {
        wchar_t c = value[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (c != name[i]) return 0;
    }
    return value[i] == L'\0';
}

rp_decision_t rp_decide(rp_action_t action, rp_target_t target,
                        const wchar_t *label, rp_risk_t model_risk)
{
    if (model_risk != RP_RISK_LOW) return RP_CONFIRM;
    if (action == RP_ACTION_LAUNCH && target == RP_TARGET_VERIFIED_APP &&
        (name_equals(label, L"spotify") || name_equals(label, L"calculator") ||
         name_equals(label, L"notepad") || name_equals(label, L"paint"))) return RP_ALLOW;
    if (action == RP_ACTION_CLICK && target == RP_TARGET_VERIFIED_SHELL &&
        (name_equals(label, L"start") || name_equals(label, L"search") ||
         name_equals(label, L"search box") || name_equals(label, L"all apps"))) return RP_ALLOW;
    if (action == RP_ACTION_CLICK && target == RP_TARGET_VERIFIED_CONTROL &&
        (name_equals(label, L"back") || name_equals(label, L"home") ||
         name_equals(label, L"new tab") || name_equals(label, L"play") ||
         name_equals(label, L"pause"))) return RP_ALLOW;
    return RP_CONFIRM;
}
