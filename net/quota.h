#ifndef ICARUS_QUOTA_H
#define ICARUS_QUOTA_H

#include <stdint.h>

#define VQ_DAILY_MAX 12u
#define VQ_INTERVAL_SECONDS 5u

typedef struct {
    uint64_t day, last, count, blocked_until;
} vq_state_t;

/* Seconds since the Windows UTC epoch. A denial leaves state unchanged. */
int vq_reserve_at(vq_state_t *state, uint64_t now);
/* Exclusively reserve one request in memory/vision-quota.dat before sending. */
int vq_reserve(void);
/* Stop further requests for the current UTC day. */
int vq_block_day(void);
/* Provider 429 cooldown. No automatic retry is performed. */
int vq_backoff(unsigned seconds);
/* One-time recovery of a saturated legacy v1 pause after a 60s cooldown. */
int vq_recover_legacy_pause(void);

#endif
