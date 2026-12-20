#ifndef ICARUS_NET_H
#define ICARUS_NET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Icarus net C/Rust ABI foundation (TKT-021).
 *
 * Ownership and lifetime contract:
 *  - All buffers are caller-owned and fixed-size. The library never borrows,
 *    retains, or stores any pointer after a call returns.
 *  - The library performs no heap allocation and exposes no destructor; the
 *    caller initializes and owns the envelope for its entire lifetime.
 *  - Every call is synchronous and read-only with respect to caller state.
 *  - The caller must pass either NULL or a valid, aligned pointer to a
 *    complete icarus_action_envelope_t (at least struct_size bytes).
 *  - A panic inside Rust never unwinds across the ABI boundary; it is caught
 *    and reported as ICARUS_NET_ERR_INTERNAL (fail-closed).
 */

#define ICARUS_NET_ABI_VERSION 1u
#define ICARUS_NET_TARGET_MAX  256u

/* Action values match the kernel safety_gate sg_action_t numbering. */
typedef enum {
    ICARUS_ACT_READ_ONLY     = 0,
    ICARUS_ACT_FOCUS_OR_HUD  = 1,
    ICARUS_ACT_EDIT_FILE     = 2,
    ICARUS_ACT_DELETE_FILE   = 3,
    ICARUS_ACT_DELETE_FOLDER = 4,
    ICARUS_ACT_BULK_OP       = 5,
    ICARUS_ACT_OUTBOUND_SEND = 6,
    ICARUS_ACT_FINANCIAL     = 7,
    ICARUS_ACT_SYSTEM_ADMIN  = 8,
    ICARUS_ACT_GUI_INPUT     = 9
} icarus_action_kind_t;

typedef enum {
    ICARUS_NET_OK                    = 0,
    ICARUS_NET_ERR_NULL_POINTER      = 1,
    ICARUS_NET_ERR_STRUCT_SIZE       = 2,
    ICARUS_NET_ERR_ABI_VERSION       = 3,
    ICARUS_NET_ERR_RESERVED_NONZERO  = 4,
    ICARUS_NET_ERR_ACTION_RANGE      = 5,
    ICARUS_NET_ERR_INTENT_ZERO       = 6,
    ICARUS_NET_ERR_TARGET_LEN_RANGE  = 7,
    ICARUS_NET_ERR_TARGET_NUL        = 8,
    ICARUS_NET_ERR_TARGET_LEN_MISMATCH = 9,
    ICARUS_NET_ERR_TARGET_UTF8       = 10,
    ICARUS_NET_ERR_TARGET_CONTROL    = 11,
    ICARUS_NET_ERR_INTERNAL          = 12
} icarus_net_status_t;

/*
 * Caller-owned action envelope.
 *  - struct_size must equal sizeof(icarus_action_envelope_t).
 *  - abi_version must equal ICARUS_NET_ABI_VERSION.
 *  - action must be within icarus_action_kind_t range.
 *  - intent_id must be non-zero.
 *  - reserved0 and reserved1 must be zero.
 *  - target_len is the UTF-8 byte length excluding the NUL terminator and
 *    must be in [1, ICARUS_NET_TARGET_MAX - 1], equal to the first NUL index.
 *  - target must be NUL-terminated, valid UTF-8, and contain no control chars.
 */
typedef struct icarus_action_envelope {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t action;
    uint32_t reserved0;
    uint64_t intent_id;
    uint32_t target_len;
    uint32_t reserved1;
    char     target[ICARUS_NET_TARGET_MAX];
} icarus_action_envelope_t;

/* Returns ICARUS_NET_ABI_VERSION. */
uint32_t icarus_net_abi_version(void);

/* Validates caller-owned envelope; returns icarus_net_status_t. */
int32_t icarus_net_validate_action(const icarus_action_envelope_t *env);

#ifdef __cplusplus
}
#endif

#endif /* ICARUS_NET_H */
