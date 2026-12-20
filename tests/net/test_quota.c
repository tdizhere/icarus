#include <stdio.h>
#include "quota.h"

static int failures;
static void check(int ok, const char *name)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main(void)
{
    vq_state_t s = {0}, before;
    uint64_t now = 86400u * 100u + 100u;
    unsigned i;
    check(!vq_reserve_at(NULL, now), "null state denied");
    check(!vq_reserve_at(&s, 0), "zero clock denied");
    check(vq_reserve_at(&s, now) && s.count == 1, "first request reserved");
    before = s;
    check(!vq_reserve_at(&s, now + 4) && s.count == before.count && s.last == before.last,
          "cooldown leaves state unchanged");
    check(!vq_reserve_at(&s, now - 1), "clock rollback denied");
    for (i = 1; i < VQ_DAILY_MAX; ++i) {
        now += VQ_INTERVAL_SECONDS;
        check(vq_reserve_at(&s, now), "next spaced request reserved");
    }
    check(!vq_reserve_at(&s, now + VQ_INTERVAL_SECONDS), "daily ceiling enforced");
    check(vq_reserve_at(&s, 86400u * 101u) && s.count == 1, "UTC day resets budget");
    s.day++;
    check(!vq_reserve_at(&s, 86400u * 101u + 10u), "inconsistent state denied");
    s.day = 101; s.blocked_until = 86400u * 101u + 120u;
    check(!vq_reserve_at(&s, 86400u * 101u + 119u), "provider cooldown enforced");
    check(vq_reserve_at(&s, 86400u * 101u + 120u) && !s.blocked_until,
          "provider cooldown expires without resetting daily count");
    return failures != 0;
}
