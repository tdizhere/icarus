#include <stdio.h>
#include "risk_policy.h"

static int failures;
static void check(int ok, const char *name)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main(void)
{
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_VERIFIED_APP, L"Spotify", RP_RISK_LOW) == RP_ALLOW,
          "verified Spotify launch allowed");
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_VERIFIED_APP, L"Notepad", RP_RISK_LOW) == RP_ALLOW,
          "verified Notepad launch allowed");
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_OTHER, L"Spotify", RP_RISK_LOW) == RP_CONFIRM,
          "unverified application denied automatic launch");
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_VERIFIED_APP, L"Spotify --argument", RP_RISK_LOW) == RP_CONFIRM,
          "arguments rejected");
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_VERIFIED_APP, L"Spotify", RP_RISK_HIGH) == RP_CONFIRM,
          "high risk requires confirmation");
    check(rp_decide(RP_ACTION_LAUNCH, RP_TARGET_VERIFIED_APP, L"Spotify", RP_RISK_UNKNOWN) == RP_CONFIRM,
          "unknown risk requires confirmation");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_SHELL, L"Search", RP_RISK_LOW) == RP_ALLOW,
          "verified shell search allowed");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_OTHER, L"Search", RP_RISK_LOW) == RP_CONFIRM,
          "unverified search requires confirmation");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_SHELL, L"Search and delete", RP_RISK_LOW) == RP_CONFIRM,
          "partial label rejected");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_SHELL, L"Delete", RP_RISK_LOW) == RP_CONFIRM,
          "destructive label rejected even if model says low");
    check(rp_decide(RP_ACTION_TYPE, RP_TARGET_VERIFIED_SHELL, L"Search", RP_RISK_LOW) == RP_CONFIRM,
          "typing requires confirmation");
    check(rp_decide(RP_ACTION_KEY, RP_TARGET_VERIFIED_APP, L"Enter", RP_RISK_LOW) == RP_CONFIRM,
          "key presses require confirmation");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_SHELL, NULL, RP_RISK_LOW) == RP_CONFIRM,
          "missing label rejected");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_CONTROL, L"New tab", RP_RISK_LOW) == RP_ALLOW,
          "verified navigation allowed");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_CONTROL, L"Delete", RP_RISK_LOW) == RP_CONFIRM,
          "verified destructive control requires confirmation");
    check(rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_CONTROL, L"Play", RP_RISK_HIGH) == RP_CONFIRM,
          "high risk overrides control allowlist");
    check(rp_decide((rp_action_t)99, RP_TARGET_VERIFIED_SHELL, L"Search", RP_RISK_LOW) == RP_CONFIRM,
          "unknown action rejected");
    return failures != 0;
}
