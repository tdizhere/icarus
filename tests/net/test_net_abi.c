/*
 * test_net_abi.c - C ABI contract tests for icarus_net.h (TKT-021).
 * Pure C11, no heap. Requires the Rust library to be built and linked:
 *   cargo build --release --manifest-path net/Cargo.toml
 *   gcc -Wall -Wextra -Werror -std=c11 -O2 -Inet \
 *       tests/net/test_net_abi.c -Lnet/target/release -licarus_net \
 *       -o tests/net/test_net_abi.exe
 * (On MinGW link the produced import library or staticlib as appropriate.)
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "icarus_net.h"

_Static_assert(sizeof(icarus_action_envelope_t) == 288, "envelope size");
_Static_assert(offsetof(icarus_action_envelope_t, struct_size) == 0, "struct_size offset");
_Static_assert(offsetof(icarus_action_envelope_t, abi_version) == 4, "abi_version offset");
_Static_assert(offsetof(icarus_action_envelope_t, action) == 8, "action offset");
_Static_assert(offsetof(icarus_action_envelope_t, reserved0) == 12, "reserved0 offset");
_Static_assert(offsetof(icarus_action_envelope_t, intent_id) == 16, "intent_id offset");
_Static_assert(offsetof(icarus_action_envelope_t, target_len) == 24, "target_len offset");
_Static_assert(offsetof(icarus_action_envelope_t, reserved1) == 28, "reserved1 offset");
_Static_assert(offsetof(icarus_action_envelope_t, target) == 32, "target offset");

static int g_total = 0;
static int g_failed = 0;

static void check(int ok, const char *name)
{
    ++g_total;
    if (!ok) {
        ++g_failed;
    }
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
}

static icarus_action_envelope_t make_valid(void)
{
    icarus_action_envelope_t e;
    const char *t = "C:\\skydive_sandbox\\note.txt";
    memset(&e, 0, sizeof(e));
    e.struct_size = (uint32_t)sizeof(e);
    e.abi_version = ICARUS_NET_ABI_VERSION;
    e.action = ICARUS_ACT_EDIT_FILE;
    e.intent_id = 7;
    e.target_len = (uint32_t)strlen(t);
    memcpy(e.target, t, e.target_len + 1);
    return e;
}

int main(void)
{
    icarus_action_envelope_t e;

    check(icarus_net_abi_version() == ICARUS_NET_ABI_VERSION, "abi_version matches constant");
    check(sizeof(icarus_action_envelope_t) == 288, "sizeof envelope == 288");

    e = make_valid();
    check(icarus_net_validate_action(&e) == ICARUS_NET_OK, "valid envelope accepted");

    check(icarus_net_validate_action(NULL) == ICARUS_NET_ERR_NULL_POINTER, "null rejected");

    e = make_valid();
    e.struct_size = (uint32_t)sizeof(e) + 1u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_STRUCT_SIZE, "wrong struct_size rejected");

    e = make_valid();
    e.abi_version = 2u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_ABI_VERSION, "wrong abi_version rejected");

    e = make_valid();
    e.reserved0 = 1u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_RESERVED_NONZERO, "reserved0 rejected");

    e = make_valid();
    e.reserved1 = 1u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_RESERVED_NONZERO, "reserved1 rejected");

    e = make_valid();
    e.action = 10u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_ACTION_RANGE, "action out of range rejected");

    e = make_valid();
    e.intent_id = 0u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_INTENT_ZERO, "zero intent_id rejected");

    e = make_valid();
    e.target_len = 0u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_LEN_RANGE, "zero target_len rejected");

    e = make_valid();
    e.target_len = ICARUS_NET_TARGET_MAX;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_LEN_RANGE, "max target_len rejected");

    e = make_valid();
    memset(e.target, 'a', sizeof(e.target));
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_NUL, "unterminated target rejected");

    e = make_valid();
    e.target_len = e.target_len - 1u;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_LEN_MISMATCH, "length mismatch rejected");

    e = make_valid();
    e.target[0] = (char)0xFF;
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_UTF8, "invalid utf8 rejected");

    e = make_valid();
    e.target[4] = '\n';
    check(icarus_net_validate_action(&e) == ICARUS_NET_ERR_TARGET_CONTROL, "control char rejected");

    e = make_valid();
    {
        icarus_action_envelope_t before;
        e.target[4] = 0x7F;
        before = e;
        (void)icarus_net_validate_action(&e);
        check(memcmp(&before, &e, sizeof(e)) == 0,
              "validation does not mutate caller fields");
    }

    e = make_valid();
    memset(e.target, 'a', 255);
    e.target[255] = '\0';
    e.target_len = 255;
    check(icarus_net_validate_action(&e) == ICARUS_NET_OK, "max length target accepted");

    e = make_valid();
    {
        const unsigned char utf8[] = { 'c', 'a', 'f', 0xC3, 0xA9, 0 };
        memset(e.target, 0, sizeof(e.target));
        memcpy(e.target, utf8, sizeof(utf8));
        e.target_len = 5u;
        check(icarus_net_validate_action(&e) == ICARUS_NET_OK, "valid non-ascii utf8 accepted");
    }

    printf("SUMMARY: %d/%d PASS, %d FAIL\n", g_total - g_failed, g_total, g_failed);
    return g_failed == 0 ? 0 : 1;
}
