#ifndef ICARUS_RISK_POLICY_H
#define ICARUS_RISK_POLICY_H

#include <wchar.h>

typedef enum { RP_ACTION_LAUNCH, RP_ACTION_CLICK, RP_ACTION_TYPE, RP_ACTION_KEY } rp_action_t;
typedef enum { RP_TARGET_VERIFIED_APP, RP_TARGET_VERIFIED_SHELL, RP_TARGET_OTHER,
               RP_TARGET_VERIFIED_CONTROL } rp_target_t;
typedef enum { RP_RISK_UNKNOWN = 0, RP_RISK_LOW, RP_RISK_HIGH } rp_risk_t;
typedef enum { RP_ALLOW, RP_CONFIRM } rp_decision_t;

/* The caller must independently verify target identity and read the actual
 * control label. Launches must use a resolved application without arguments.
 * Model risk can increase caution but cannot authorize an unverified target. */
rp_decision_t rp_decide(rp_action_t action, rp_target_t target,
                        const wchar_t *label, rp_risk_t model_risk);

#endif
