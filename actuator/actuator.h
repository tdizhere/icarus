#ifndef SKYDIVE_ACTUATOR_H
#define SKYDIVE_ACTUATOR_H

/*
 * actuator.h - Hybrid Win32 action actuator (TKT-016).
 *
 * Pure C11 + Win32, ZERO heap calls, ZERO DB refs.
 * Every action is fail-closed behind sg_evaluate() BEFORE any execution.
 * dry_run == true validates policy + payload and returns without touching
 * the real cursor, keyboard, clipboard, or launching a process.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <windows.h>

#include "safety_gate.h"
#include "launcher.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_MAX_CHORD_KEYS  8
#define ACT_MAX_TEXT_WCHARS 1024
#define ACT_MAX_CLICKS      3

typedef enum {
    ACT_CLICK_ABS    = 0, /* absolute mouse click, clamped to virtual desktop */
    ACT_TYPE_UNICODE = 1, /* literal unicode code units via KEYEVENTF_UNICODE */
    ACT_KEY_CHORD    = 2, /* key down in order, key up in reverse */
    ACT_PASTE_TEXT   = 3, /* zero-heap clipboard-free paste: text + \n/\t keys */
    ACT_LAUNCH_APP   = 4, /* delegated to sg_launch_detached() */
    ACT_MOVE_ABS     = 5  /* move pointer to an in-bounds virtual desktop point */
} act_kind_t;

typedef enum {
    ACT_BTN_LEFT   = 0,
    ACT_BTN_RIGHT  = 1,
    ACT_BTN_MIDDLE = 2
} act_button_t;

typedef enum {
    ACT_OK              = 0,
    ACT_ERR_DENIED      = 1, /* safety_gate or launcher denied */
    ACT_ERR_BAD_INPUT   = 2, /* NULL, bad kind/scope/action binding, bad value */
    ACT_ERR_TOO_LONG    = 3, /* text/chord/path exceeds fixed capacity */
    ACT_ERR_SEND_FAILED = 4, /* SendInput rejected or partial injection */
    ACT_ERR_LAUNCH      = 5  /* sg_launch_detached() failed */
} act_status_t;

typedef struct {
    int32_t x;
    int32_t y;
} act_point_t;

typedef struct {
    act_kind_t kind;

    /* ACT_CLICK_ABS / ACT_MOVE_ABS */
    int32_t      x;
    int32_t      y;
    act_button_t button;
    uint16_t     click_count; /* 1..ACT_MAX_CLICKS */

    /* ACT_TYPE_UNICODE / ACT_PASTE_TEXT.
     * text_len == 0 => bounded NUL scan; >0 => exact length, no embedded NUL. */
    const wchar_t *text;
    size_t         text_len;

    /* ACT_KEY_CHORD: virtual-key codes, pressed in order, released reversed. */
    uint16_t chord[ACT_MAX_CHORD_KEYS];
    size_t   chord_len;

    /* ACT_LAUNCH_APP: exe_path and optional args for sg_launch_detached(). */
    const wchar_t *app_path;
    const wchar_t *app_args;
} act_command_t;

/* ---------- pure coordinate helpers (no side effects, testable) ---------- */

/* Clamp v into [lo, hi]; reversed bounds are normalized. */
int32_t act_clamp_coord(int32_t v, int32_t lo, int32_t hi);

/* Virtual desktop origin/size from GetSystemMetrics; false if non-positive. */
bool act_get_virtual_bounds(act_point_t *origin, act_point_t *size);

/* Clamp an arbitrary screen point into the virtual desktop rectangle. */
act_point_t act_clamp_point(int32_t x, int32_t y);

/* ---------- SendInput struct builders (zero heap, fixed stack outputs) ---------- */

/*
 * Build 2*click_count mouse INPUT events: MOUSEEVENTF_MOVE|ABSOLUTE|VIRTUALDESK
 * on the first press, button down/up pairs at normalized 0..65535 coordinates.
 * Returns false (and *out_count = 0) on bad input or insufficient capacity.
 */
bool act_build_mouse_click(INPUT *out, size_t cap, size_t *out_count,
                           act_point_t pt, act_button_t button, uint16_t click_count);

/* Build one absolute movement event. Reject points outside the virtual desktop. */
bool act_build_mouse_move(INPUT *out, size_t cap, size_t *out_count, act_point_t pt);

/*
 * Build one keyboard INPUT for a unicode code unit: wVk = 0, wScan = ch,
 * flags = KEYEVENTF_UNICODE (| KEYEVENTF_KEYUP when key_up). Rejects NUL.
 */
bool act_build_unicode_key(INPUT *out, size_t cap, size_t *out_count,
                           wchar_t ch, bool key_up);

/*
 * Build 2*n keyboard INPUT events for a chord: all keys down in order, then
 * up in reverse order. Extended VKs carry KEYEVENTF_EXTENDEDKEY.
 */
bool act_build_key_chord(INPUT *out, size_t cap, size_t *out_count,
                         const uint16_t *vks, size_t n);

/* ---------- fail-closed entry point ---------- */

/*
 * act_execute():
 *   1. Calls sg_evaluate(st, req, now_qpc) FIRST; any verdict != SG_ALLOW
 *      returns ACT_ERR_DENIED with zero actuator work.
 *   2. Binds cmd->kind to the request action/scope (GUI_INPUT+APP for mouse,
 *      typing, chords, paste; GUI_INPUT or confirmed SYSTEM_ADMIN + APP for
 *      ACT_LAUNCH_APP) so a GREEN request cannot smuggle an input action.
 *   3. ACT_LAUNCH_APP delegates to sg_launch_detached() (dry_run forwarded).
 *   4. dry_run == true returns ACT_OK after validation without SendInput.
 *   5. Otherwise performs the injection and reports SendInput status.
 */
int act_execute(const sg_control_state_t *st,
                const sg_request_t       *req,
                int64_t                   now_qpc,
                const act_command_t      *cmd,
                bool                      dry_run,
                sg_decision_t            *out_decision);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_ACTUATOR_H */
