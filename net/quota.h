#ifndef ICARUS_QUOTA_H
#define ICARUS_QUOTA_H

#include <stdint.h>

#define VQ_DAILY_MAX 12u
#define VQ_INTERVAL_SECONDS 5u

typedef struct {
    uint64_t day, last, count;
} vq_state_t;

/* Seconds since the Windows UTC epoch. A denial leaves state unchanged. */
int vq_reserve_at(vq_state_t *state, uint64_t now);
/* Exclusively reserve one request in memory/vision-quota.dat before sending. */
int vq_reserve(void);
/* Stop further requests for the current UTC day after a provider 429. */
int vq_block_day(void);

#endif
