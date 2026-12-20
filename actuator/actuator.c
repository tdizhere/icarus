#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <wchar.h>
#include <string.h>

#include "actuator.h"

/* ---------- local helpers (fail-closed, zero heap) ---------- */

static sg_decision_t act_decide(sg_verdict_t verdict, sg_lane_t lane, const char *reason)
{
    sg_decision_t d;
    d.verdict = verdict;
    d.lane = lane;
    d.use_recycle_bin = false;
    d.reason = reason;
    return d;
}

int32_t act_clamp_coord(int32_t v, int32_t lo, int32_t hi)
{
    int32_t t;
    if (lo > hi) {
        t = lo;
        lo = hi;
        hi = t;
    }
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

bool act_get_virtual_bounds(act_point_t *origin, act_point_t *size)
{
    int w, h;
    if (!origin || !size) return false;
    w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w <= 0 || h <= 0) return false;
    origin->x = (int32_t)GetSystemMetrics(SM_XVIRTUALSCREEN);
    origin->y = (int32_t)GetSystemMetrics(SM_YVIRTUALSCREEN);
    size->x = (int32_t)w;
    size->y = (int32_t)h;
    return true;
}

static int32_t act_clamp_i64(int32_t v, int64_t lo, int64_t hi)
{
    if ((int64_t)v < lo) {
        if (lo < (int64_t)INT32_MIN) return INT32_MIN;
        return (int32_t)lo;
    }
    if ((int64_t)v > hi) {
        if (hi > (int64_t)INT32_MAX) return INT32_MAX;
        return (int32_t)hi;
    }
    return v;
}

act_point_t act_clamp_point(int32_t x, int32_t y)
{
    act_point_t origin, size, out;
    if (!act_get_virtual_bounds(&origin, &size)) {
        out.x = 0;
        out.y = 0;
        return out;
    }
    out.x = act_clamp_i64(x, (int64_t)origin.x, (int64_t)origin.x + (int64_t)size.x - 1);
    out.y = act_clamp_i64(y, (int64_t)origin.y, (int64_t)origin.y + (int64_t)size.y - 1);
    return out;
}

/* Normalize an absolute axis position into Win32 0..65535 virtual-desktop space. */
static int32_t act_norm_axis(int32_t pos, int32_t origin, int32_t span)
{
    int64_t denom, rel, n;
    if (span <= 1) return 0;
    denom = (int64_t)span - 1;
    rel = (int64_t)pos - (int64_t)origin;
    if (rel < 0) rel = 0;
    if (rel > denom) rel = denom;
    n = (rel * 65535LL) / denom;
    if (n < 0) n = 0;
    if (n > 65535) n = 65535;
    return (int32_t)n;
}

static bool act_vk_is_extended(uint16_t vk)
{
    switch (vk) {
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_NUMLOCK:
    case VK_DIVIDE:
    case VK_RCONTROL:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_APPS:
    case VK_SNAPSHOT:
    case VK_CANCEL:
        return true;
    default:
        return false;
    }
}

/* ---------- SendInput struct builders ---------- */

bool act_build_mouse_move(INPUT *out, size_t cap, size_t *out_count, act_point_t pt)
{
    act_point_t origin, size;
    if (out_count) *out_count = 0;
    if (!out || !out_count || cap < 1 || !act_get_virtual_bounds(&origin, &size)) return false;
    if ((int64_t)pt.x < origin.x || (int64_t)pt.y < origin.y ||
        (int64_t)pt.x >= (int64_t)origin.x + size.x ||
        (int64_t)pt.y >= (int64_t)origin.y + size.y) return false;
    memset(out, 0, sizeof(*out));
    out->type = INPUT_MOUSE;
    out->mi.dx = (LONG)act_norm_axis(pt.x, origin.x, size.x);
    out->mi.dy = (LONG)act_norm_axis(pt.y, origin.y, size.y);
    out->mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    *out_count = 1;
    return true;
}

bool act_build_mouse_click(INPUT *out, size_t cap, size_t *out_count,
                           act_point_t pt, act_button_t button, uint16_t click_count)
{
    act_point_t origin, size, clamped;
    DWORD down_flag, up_flag;
    size_t need, i, k;
    int32_t ndx, ndy;

    if (out_count) *out_count = 0;
    if (!out || !out_count) return false;
    if (click_count == 0 || click_count > (uint16_t)ACT_MAX_CLICKS) return false;
    need = (size_t)click_count * 2u;
    if (cap < need) return false;
    if (!act_get_virtual_bounds(&origin, &size)) return false;

    switch (button) {
    case ACT_BTN_LEFT:   down_flag = MOUSEEVENTF_LEFTDOWN;   up_flag = MOUSEEVENTF_LEFTUP;   break;
    case ACT_BTN_RIGHT:  down_flag = MOUSEEVENTF_RIGHTDOWN;  up_flag = MOUSEEVENTF_RIGHTUP;  break;
    case ACT_BTN_MIDDLE: down_flag = MOUSEEVENTF_MIDDLEDOWN; up_flag = MOUSEEVENTF_MIDDLEUP; break;
    default: return false;
    }

    clamped = act_clamp_point(pt.x, pt.y);
    ndx = act_norm_axis(clamped.x, origin.x, size.x);
    ndy = act_norm_axis(clamped.y, origin.y, size.y);

    k = 0;
    for (i = 0; i < (size_t)click_count; ++i) {
        INPUT down, up;
        memset(&down, 0, sizeof(down));
        memset(&up, 0, sizeof(up));

        down.type = INPUT_MOUSE;
        down.mi.dx = (LONG)ndx;
        down.mi.dy = (LONG)ndy;
        down.mi.dwFlags = down_flag;
        if (i == 0) {
            down.mi.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        }

        up.type = INPUT_MOUSE;
        up.mi.dx = (LONG)ndx;
        up.mi.dy = (LONG)ndy;
        up.mi.dwFlags = up_flag;

        out[k++] = down;
        out[k++] = up;
    }
    *out_count = k;
    return true;
}

bool act_build_unicode_key(INPUT *out, size_t cap, size_t *out_count,
                           wchar_t ch, bool key_up)
{
    DWORD flags;
    if (out_count) *out_count = 0;
    if (!out || !out_count || cap < 1) return false;
    if (ch == L'\0') return false;

    flags = KEYEVENTF_UNICODE;
    if (key_up) flags |= KEYEVENTF_KEYUP;

    memset(&out[0], 0, sizeof(out[0]));
    out[0].type = INPUT_KEYBOARD;
    out[0].ki.wVk = 0;
    out[0].ki.wScan = (WORD)ch;
    out[0].ki.dwFlags = flags;
    out[0].ki.time = 0;
    out[0].ki.dwExtraInfo = 0;
    *out_count = 1;
    return true;
}

bool act_build_key_chord(INPUT *out, size_t cap, size_t *out_count,
                         const uint16_t *vks, size_t n)
{
    size_t i, k;
    if (out_count) *out_count = 0;
    if (!out || !vks || !out_count) return false;
    if (n == 0 || n > (size_t)ACT_MAX_CHORD_KEYS) return false;
    if (cap < n * 2u) return false;
    for (i = 0; i < n; ++i) {
        if (vks[i] == 0) return false;
    }

    k = 0;
    for (i = 0; i < n; ++i) {
        DWORD flags = act_vk_is_extended(vks[i]) ? KEYEVENTF_EXTENDEDKEY : 0u;
        memset(&out[k], 0, sizeof(out[k]));
        out[k].type = INPUT_KEYBOARD;
        out[k].ki.wVk = (WORD)vks[i];
        out[k].ki.wScan = (WORD)MapVirtualKeyW((UINT)vks[i], MAPVK_VK_TO_VSC);
        out[k].ki.dwFlags = flags;
        ++k;
    }
    for (i = n; i-- > 0;) {
        DWORD flags = KEYEVENTF_KEYUP;
        if (act_vk_is_extended(vks[i])) flags |= KEYEVENTF_EXTENDEDKEY;
        memset(&out[k], 0, sizeof(out[k]));
        out[k].type = INPUT_KEYBOARD;
        out[k].ki.wVk = (WORD)vks[i];
        out[k].ki.wScan = (WORD)MapVirtualKeyW((UINT)vks[i], MAPVK_VK_TO_VSC);
        out[k].ki.dwFlags = flags;
        ++k;
    }
    *out_count = k;
    return true;
}

/* ---------- payload validation ---------- */

enum {
    ACT_TEXT_OK   = 0,
    ACT_TEXT_BAD  = 1,
    ACT_TEXT_LONG = 2
};

static int act_text_measure(const wchar_t *text, size_t given, size_t *out_len)
{
    size_t i;
    if (!text || !out_len) return ACT_TEXT_BAD;
    if (given > 0) {
        if (given > (size_t)ACT_MAX_TEXT_WCHARS) return ACT_TEXT_LONG;
        for (i = 0; i < given; ++i) {
            if (text[i] == L'\0') return ACT_TEXT_BAD;
        }
        *out_len = given;
        return ACT_TEXT_OK;
    }
    for (i = 0; i < (size_t)ACT_MAX_TEXT_WCHARS; ++i) {
        if (text[i] == L'\0') break;
    }
    if (i == 0) return ACT_TEXT_BAD;
    if (i == (size_t)ACT_MAX_TEXT_WCHARS && text[i] != L'\0') return ACT_TEXT_LONG;
    *out_len = i;
    return ACT_TEXT_OK;
}

static bool act_req_is_gui_app(const sg_request_t *req)
{
    return (req->action == SG_ACT_GUI_INPUT || req->action == SG_ACT_CONFIRMED_GUI_INPUT) &&
           req->declared_scope == SG_SCOPE_APP;
}

static act_status_t act_validate(const act_command_t *cmd, const sg_request_t *req)
{
    size_t len = 0;
    size_t i;
    int tr;

    if (!cmd || !req) return ACT_ERR_BAD_INPUT;

    switch (cmd->kind) {
    case ACT_MOVE_ABS: {
        INPUT input;
        size_t count;
        act_point_t pt = {cmd->x, cmd->y};
        if (!act_req_is_gui_app(req) || !act_build_mouse_move(&input, 1, &count, pt))
            return ACT_ERR_BAD_INPUT;
        return ACT_OK;
    }
    case ACT_CLICK_ABS:
        if (!act_req_is_gui_app(req)) return ACT_ERR_BAD_INPUT;
        if (cmd->click_count == 0 || cmd->click_count > (uint16_t)ACT_MAX_CLICKS)
            return ACT_ERR_BAD_INPUT;
        if (cmd->button != ACT_BTN_LEFT &&
            cmd->button != ACT_BTN_RIGHT &&
            cmd->button != ACT_BTN_MIDDLE)
            return ACT_ERR_BAD_INPUT;
        return ACT_OK;

    case ACT_TYPE_UNICODE:
    case ACT_PASTE_TEXT:
        if (!act_req_is_gui_app(req)) return ACT_ERR_BAD_INPUT;
        tr = act_text_measure(cmd->text, cmd->text_len, &len);
        if (tr == ACT_TEXT_LONG) return ACT_ERR_TOO_LONG;
        if (tr != ACT_TEXT_OK) return ACT_ERR_BAD_INPUT;
        return ACT_OK;

    case ACT_KEY_CHORD:
        if (!act_req_is_gui_app(req)) return ACT_ERR_BAD_INPUT;
        if (cmd->chord_len == 0) return ACT_ERR_BAD_INPUT;
        if (cmd->chord_len > (size_t)ACT_MAX_CHORD_KEYS) return ACT_ERR_TOO_LONG;
        for (i = 0; i < cmd->chord_len; ++i) {
            if (cmd->chord[i] == 0) return ACT_ERR_BAD_INPUT;
        }
        return ACT_OK;

    case ACT_LAUNCH_APP:
        if ((req->action != SG_ACT_GUI_INPUT && req->action != SG_ACT_SYSTEM_ADMIN) ||
            req->declared_scope != SG_SCOPE_APP)
            return ACT_ERR_BAD_INPUT;
        if (!cmd->app_path || cmd->app_path[0] == L'\0') return ACT_ERR_BAD_INPUT;
        if (wcslen(cmd->app_path) >= (size_t)SKYDIVE_MAX_PATH_WCHARS) return ACT_ERR_TOO_LONG;
        if (cmd->app_args != NULL && wcslen(cmd->app_args) > (size_t)SG_LAUNCH_MAX_CMDLINE)
            return ACT_ERR_TOO_LONG;
        return ACT_OK;

    default:
        return ACT_ERR_BAD_INPUT;
    }
}

/* ---------- Win32 injection helpers ---------- */

static int act_send(const INPUT *ins, size_t n)
{
    UINT sent;
    if (!ins || n == 0 || n > (size_t)0xFFFFFFFFu) return (int)ACT_ERR_SEND_FAILED;
    sent = SendInput((UINT)n, (LPINPUT)ins, (int)sizeof(INPUT));
    if (sent != (UINT)n) return (int)ACT_ERR_SEND_FAILED;
    return (int)ACT_OK;
}

static int act_send_unicode_char(wchar_t ch)
{
    INPUT pair[2];
    size_t n = 0;
    if (!act_build_unicode_key(&pair[0], 1, &n, ch, false)) return (int)ACT_ERR_BAD_INPUT;
    if (!act_build_unicode_key(&pair[1], 1, &n, ch, true)) return (int)ACT_ERR_BAD_INPUT;
    return act_send(pair, 2);
}

static int act_tap_vk(uint16_t vk)
{
    INPUT pair[2];
    size_t n = 0;
    uint16_t one[1];
    one[0] = vk;
    if (!act_build_key_chord(pair, 2, &n, one, 1)) return (int)ACT_ERR_BAD_INPUT;
    return act_send(pair, n);
}

static int act_run_paste(const wchar_t *text, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        wchar_t ch = text[i];
        int rc;
        if (ch == L'\r') continue;
        if (ch == L'\n') {
            rc = act_tap_vk((uint16_t)VK_RETURN);
        } else if (ch == L'\t') {
            rc = act_tap_vk((uint16_t)VK_TAB);
        } else {
            rc = act_send_unicode_char(ch);
        }
        if (rc != (int)ACT_OK) return rc;
    }
    return (int)ACT_OK;
}

/* ---------- fail-closed entry point ---------- */

int act_execute(const sg_control_state_t *st,
                const sg_request_t       *req,
                int64_t                   now_qpc,
                const act_command_t      *cmd,
                bool                      dry_run,
                sg_decision_t            *out_decision)
{
    sg_decision_t dec;
    act_status_t vrc;

    if (!st || !req || !cmd) {
        dec = act_decide(SG_DENY_BAD_INPUT,
                         req ? sg_classify_lane(req->action) : SG_LANE_RED,
                         "act_bad_input");
        if (out_decision) *out_decision = dec;
        return (int)ACT_ERR_BAD_INPUT;
    }

    /* 1. Fail-closed: safety gate BEFORE any actuator work or dispatch. */
    dec = sg_evaluate(st, req, now_qpc);
    if (out_decision) *out_decision = dec;
    if (dec.verdict != SG_ALLOW) {
        return (int)ACT_ERR_DENIED;
    }

    /* 2. Bind command kind to the request action/scope (no GREEN smuggling). */
    vrc = act_validate(cmd, req);
    if (vrc != ACT_OK) {
        if (out_decision) {
            *out_decision = act_decide(SG_DENY_BAD_INPUT, dec.lane,
                                       vrc == ACT_ERR_TOO_LONG ? "act_too_long" : "act_bad_input");
        }
        return (int)vrc;
    }

    /* 3. Process launch: delegate policy + optional spawn to launcher. */
    if (cmd->kind == ACT_LAUNCH_APP) {
        uint32_t pid = 0;
        int lrc;
        dec = sg_evaluate(st, req, now_qpc);
        lrc = sg_launch_detached(st, req, now_qpc, cmd->app_path, cmd->app_args,
                                 dry_run, &dec, &pid);
        if (out_decision) *out_decision = dec;
        if (lrc == SG_LAUNCH_OK) return (int)ACT_OK;
        if (lrc == SG_LAUNCH_ERR_DENIED) return (int)ACT_ERR_DENIED;
        return (int)ACT_ERR_LAUNCH;
    }

    /* 4. Dry run: policy + payload validated above; never calls SendInput. */
    if (dry_run) return (int)ACT_OK;

    /* 5. Real injection. */
    switch (cmd->kind) {
    case ACT_MOVE_ABS: {
        INPUT input;
        size_t count = 0;
        act_point_t pt = {cmd->x, cmd->y};
        if (!act_build_mouse_move(&input, 1, &count, pt)) return (int)ACT_ERR_BAD_INPUT;
        return act_send(&input, count);
    }
    case ACT_CLICK_ABS: {
        INPUT ins[ACT_MAX_CLICKS * 2];
        size_t n = 0;
        act_point_t pt;
        pt.x = cmd->x;
        pt.y = cmd->y;
        if (!act_build_mouse_click(ins, (size_t)(ACT_MAX_CLICKS * 2), &n,
                                   pt, cmd->button, cmd->click_count)) {
            if (out_decision) {
                *out_decision = act_decide(SG_DENY_BAD_INPUT, dec.lane, "act_build_failed");
            }
            return (int)ACT_ERR_BAD_INPUT;
        }
        return act_send(ins, n);
    }

    case ACT_TYPE_UNICODE: {
        size_t len = 0;
        size_t i;
        if (act_text_measure(cmd->text, cmd->text_len, &len) != ACT_TEXT_OK)
            return (int)ACT_ERR_BAD_INPUT;
        for (i = 0; i < len; ++i) {
            int rc = act_send_unicode_char(cmd->text[i]);
            if (rc != (int)ACT_OK) return rc;
        }
        return (int)ACT_OK;
    }

    case ACT_KEY_CHORD: {
        INPUT ins[ACT_MAX_CHORD_KEYS * 2];
        size_t n = 0;
        if (!act_build_key_chord(ins, (size_t)(ACT_MAX_CHORD_KEYS * 2), &n,
                                 cmd->chord, cmd->chord_len)) {
            if (out_decision) {
                *out_decision = act_decide(SG_DENY_BAD_INPUT, dec.lane, "act_build_failed");
            }
            return (int)ACT_ERR_BAD_INPUT;
        }
        return act_send(ins, n);
    }

    case ACT_PASTE_TEXT: {
        size_t len = 0;
        if (act_text_measure(cmd->text, cmd->text_len, &len) != ACT_TEXT_OK)
            return (int)ACT_ERR_BAD_INPUT;
        return act_run_paste(cmd->text, len);
    }

    default:
        return (int)ACT_ERR_BAD_INPUT;
    }
}
