/*
 * test_actuator.c - deterministic tests for actuator.h / actuator.c (TKT-016).
 * Pure C11 + Win32, zero external framework, zero heap.
 * All real-input paths are exercised only via dry_run == true; denial paths
 * are run with dry_run == false to prove the gate blocks before SendInput.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "actuator.h"

#define QPC_FREQ     10000000LL
#define TICKS_PER_MS (QPC_FREQ / 1000LL)
#define ESC_MS       500LL

#define CHROME_EXE   L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"
#define CMD_EXE      L"C:\\Windows\\System32\\cmd.exe"
#define SAFE_TXT     L"C:\\skydive_sandbox\\notes.txt"

static int g_total  = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) ++g_failed;
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
}

static void init_state(sg_control_state_t *s)
{
    sg_control_init(s, QPC_FREQ, ESC_MS);
}

static sg_request_t make_req(int64_t epoch, int64_t qpc)
{
    sg_request_t r;
    memset(&r, 0, sizeof(r));
    r.intent_id             = 7;
    r.issued_epoch          = epoch;
    r.issued_qpc            = qpc;
    r.max_age_ms            = 2000;
    r.action                = SG_ACT_GUI_INPUT;
    r.declared_scope        = SG_SCOPE_APP;
    r.target_path           = NULL;
    r.target_is_dir         = false;
    r.from_untrusted_screen = false;
    r.confirm_intent_id     = 0;
    r.user_confirmed        = false;
    return r;
}

static act_command_t make_click(int32_t x, int32_t y)
{
    act_command_t c;
    memset(&c, 0, sizeof(c));
    c.kind        = ACT_CLICK_ABS;
    c.x           = x;
    c.y           = y;
    c.button      = ACT_BTN_LEFT;
    c.click_count = 1;
    return c;
}

static act_command_t make_text(act_kind_t kind, const wchar_t *text)
{
    act_command_t c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.text = text;
    return c;
}

static act_command_t make_chord(const uint16_t *vks, size_t n)
{
    act_command_t c;
    size_t i;
    memset(&c, 0, sizeof(c));
    c.kind = ACT_KEY_CHORD;
    if (vks) {
        for (i = 0; i < n && i < (size_t)ACT_MAX_CHORD_KEYS; ++i) c.chord[i] = vks[i];
    }
    c.chord_len = n;
    return c;
}

static act_command_t make_launch(const wchar_t *path, const wchar_t *args)
{
    act_command_t c;
    memset(&c, 0, sizeof(c));
    c.kind     = ACT_LAUNCH_APP;
    c.app_path = path;
    c.app_args = args;
    return c;
}

static wchar_t g_long_text[ACT_MAX_TEXT_WCHARS + 2];

int main(void)
{
    sg_control_state_t st;
    sg_request_t req, req2;
    sg_decision_t dec;
    act_command_t cmd;
    const int64_t now = 1000000LL * TICKS_PER_MS;
    int rc;
    size_t i;

    for (i = 0; i < (size_t)ACT_MAX_TEXT_WCHARS + 1; ++i) g_long_text[i] = L'a';
    g_long_text[ACT_MAX_TEXT_WCHARS + 1] = L'\0';

    /* ================= A. allowed dry_run paths ================= */
    init_state(&st);
    {
        POINT before, after;
        bool got_before = GetCursorPos(&before) != 0;

        req = make_req(st.epoch, now);

        cmd = make_click(10, 20);
        dec.verdict = SG_DENY_BAD_INPUT;
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW && dec.lane == SG_LANE_YELLOW,
              "A1 click allowed dry_run returns OK with YELLOW allow decision");

        cmd = make_text(ACT_TYPE_UNICODE, L"Hello \u4e16\u754c");
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW,
              "A2 type_unicode allowed dry_run returns OK");

        {
            uint16_t keys[3] = { VK_CONTROL, VK_SHIFT, VK_ESCAPE };
            cmd = make_chord(keys, 3);
            rc = act_execute(&st, &req, now, &cmd, true, &dec);
            check(rc == ACT_OK && dec.verdict == SG_ALLOW,
                  "A3 key_chord allowed dry_run returns OK");
        }

        cmd = make_text(ACT_PASTE_TEXT, L"line1\nline2\ttab");
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW,
              "A4 paste_text allowed dry_run returns OK");

        cmd = make_launch(CHROME_EXE, L"--new-window");
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW,
              "A5 launch_app allowlisted chrome dry_run returns OK");

        cmd = make_launch(CHROME_EXE, NULL);
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW,
              "A6 launch_app without args dry_run returns OK");

        req2 = make_req(st.epoch, now);
        req2.action           = SG_ACT_SYSTEM_ADMIN;
        req2.intent_id        = 55;
        req2.confirm_intent_id = 55;
        req2.user_confirmed   = true;
        cmd = make_launch(CHROME_EXE, NULL);
        rc = act_execute(&st, &req2, now, &cmd, true, &dec);
        check(rc == ACT_OK && dec.verdict == SG_ALLOW && dec.lane == SG_LANE_RED,
              "A7 confirmed RED SYSTEM_ADMIN launch dry_run returns OK");

        if (got_before) {
            bool got_after = GetCursorPos(&after) != 0;
            check(got_after && before.x == after.x && before.y == after.y,
                  "A8 dry_run actions left the real cursor untouched");
        } else {
            check(true, "A8 cursor position unavailable on this session (skipped)");
        }
    }

    /* ================= B. gate denials before actuator runs ================= */
    init_state(&st);
    req = make_req(st.epoch, now);
    cmd = make_click(5, 5);

    /* B1 killswitch (double Escape within window) */
    {
        sg_control_state_t ks;
        int64_t t0 = 8000LL * TICKS_PER_MS;
        bool first, second;
        init_state(&ks);
        first  = sg_on_escape_key(&ks, t0);
        second = sg_on_escape_key(&ks, t0 + 100LL * TICKS_PER_MS);
        req = make_req(ks.epoch, t0 + 100LL * TICKS_PER_MS);
        dec.verdict = SG_ALLOW;
        rc = act_execute(&ks, &req, t0 + 100LL * TICKS_PER_MS, &cmd, false, &dec);
        check(!first && second && ks.kill_active != 0 &&
              rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_KILLSWITCH,
              "B1 killswitch blocks click before execution (dry_run=false)");

        /* B2 killswitch also blocks launch */
        {
            act_command_t lc = make_launch(CHROME_EXE, NULL);
            rc = act_execute(&ks, &req, t0 + 100LL * TICKS_PER_MS, &lc, true, &dec);
            check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_KILLSWITCH,
                  "B2 killswitch blocks launch before delegation");
        }
    }

    /* B3 human preemption */
    {
        sg_control_state_t ps;
        init_state(&ps);
        sg_on_human_input(&ps);
        req = make_req(ps.epoch, now);
        dec.verdict = SG_ALLOW;
        rc = act_execute(&ps, &req, now, &cmd, false, &dec);
        check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_PREEMPTED &&
              dec.reason != NULL && strcmp(dec.reason, "human_preempt") == 0,
              "B3 physical human preemption blocks click before execution");
    }

    /* B4 stale epoch */
    init_state(&st);
    req = make_req(st.epoch + 1, now);
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_STALE_EPOCH,
          "B4 stale epoch blocks click before execution");

    /* B5 stale qpc age */
    req = make_req(st.epoch, now - 3000LL * TICKS_PER_MS);
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_STALE_EPOCH &&
          dec.reason != NULL && strcmp(dec.reason, "stale_qpc") == 0,
          "B5 stale qpc age blocks click before execution");

    /* B6 future issued_qpc (non-monotonic) */
    req = make_req(st.epoch, now + TICKS_PER_MS);
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_STALE_EPOCH,
          "B6 future issued_qpc blocks click before execution");

    /* B7 prompt injection on GUI input */
    req = make_req(st.epoch, now);
    req.from_untrusted_screen = true;
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_PROMPT_INJ &&
          dec.reason != NULL && strcmp(dec.reason, "prompt_injection") == 0,
          "B7 untrusted-screen prompt injection blocks click");

    /* B8 prompt injection on launch */
    {
        act_command_t lc = make_launch(CHROME_EXE, NULL);
        rc = act_execute(&st, &req, now, &lc, false, &dec);
        check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_PROMPT_INJ,
              "B8 untrusted-screen prompt injection blocks launch");
    }

    /* B9 RED SYSTEM_ADMIN launch without confirmation */
    req = make_req(st.epoch, now);
    req.action = SG_ACT_SYSTEM_ADMIN;
    {
        act_command_t lc = make_launch(CHROME_EXE, NULL);
        dec.verdict = SG_ALLOW;
        rc = act_execute(&st, &req, now, &lc, false, &dec);
        check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_UNCONFIRMED,
              "B9 RED launch without confirmation denied");

        req.user_confirmed    = true;
        req.confirm_intent_id = 999; /* mismatched intent binding */
        rc = act_execute(&st, &req, now, &lc, false, &dec);
        check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_UNCONFIRMED,
              "B10 RED launch with mismatched confirm_intent_id denied");
    }

    /* B11 protected target path */
    req = make_req(st.epoch, now);
    req.target_path = CMD_EXE;
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_PROTECTED,
          "B11 protected target path blocks action");

    /* B12 wildcard target path */
    req = make_req(st.epoch, now);
    req.target_path = L"C:\\Users\\x\\*.exe";
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict == SG_DENY_WILDCARD,
          "B12 wildcard target path blocks action");

    /* ================= C. fail-closed binding / bypass attempts ================= */
    init_state(&st);
    req = make_req(st.epoch, now);

    /* C1 GREEN read-only trying to smuggle a click */
    req.action = SG_ACT_READ_ONLY;
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C1 GREEN read-only request cannot smuggle click");

    /* C2 GREEN read-only trying to smuggle a launch */
    {
        act_command_t lc = make_launch(CHROME_EXE, NULL);
        rc = act_execute(&st, &req, now, &lc, true, &dec);
        check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
              "C2 GREEN read-only request cannot smuggle launch");
    }

    /* C3 scope mismatch for GUI input */
    req = make_req(st.epoch, now);
    req.declared_scope = SG_SCOPE_FILE;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C3 FILE scope rejected for GUI click");

    /* C4 confirmed RED SYSTEM_ADMIN cannot smuggle a click */
    req = make_req(st.epoch, now);
    req.action            = SG_ACT_SYSTEM_ADMIN;
    req.intent_id         = 55;
    req.confirm_intent_id = 55;
    req.user_confirmed    = true;
    rc = act_execute(&st, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C4 confirmed RED SYSTEM_ADMIN cannot smuggle click");

    /* C5-C7 NULL arguments */
    req = make_req(st.epoch, now);
    dec.verdict = SG_ALLOW;
    rc = act_execute(NULL, &req, now, &cmd, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C5 NULL control state rejected");
    dec.verdict = SG_ALLOW;
    rc = act_execute(&st, NULL, now, &cmd, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C6 NULL request rejected");
    rc = act_execute(&st, &req, now, NULL, false, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C7 NULL command rejected");

    /* C8 unknown command kind */
    cmd.kind = (act_kind_t)99;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT && dec.verdict == SG_DENY_BAD_INPUT,
          "C8 unknown action kind rejected");

    /* ================= D. coordinate clamping ================= */
    check(act_clamp_coord(-50, 0, 100) == 0 &&
          act_clamp_coord(150, 0, 100) == 100 &&
          act_clamp_coord(42, 0, 100) == 42,
          "D1 act_clamp_coord clamps below/above/in-range");
    check(act_clamp_coord(5, 10, 0) == 5 &&
          act_clamp_coord(-1, 10, 0) == 0 &&
          act_clamp_coord(11, 10, 0) == 10,
          "D2 act_clamp_coord normalizes reversed bounds");
    check(act_clamp_coord(INT32_MAX, INT32_MIN, INT32_MAX) == INT32_MAX &&
          act_clamp_coord(INT32_MIN, INT32_MIN, INT32_MAX) == INT32_MIN &&
          act_clamp_coord(INT32_MAX, -10, 10) == 10 &&
          act_clamp_coord(INT32_MIN, -10, 10) == -10,
          "D3 act_clamp_coord handles extreme int32 limits");

    {
        act_point_t origin, size, p, corner;
        bool bounds_ok = act_get_virtual_bounds(&origin, &size);
        check(bounds_ok && size.x > 0 && size.y > 0,
              "D4 virtual desktop bounds are valid and positive");

        p = act_clamp_point(INT32_MAX, INT32_MIN);
        check(p.x >= origin.x && p.x <= origin.x + size.x - 1 &&
              p.y >= origin.y && p.y <= origin.y + size.y - 1,
              "D5 act_clamp_point(INT32_MAX, INT32_MIN) clamped inside desktop");

        p = act_clamp_point(origin.x, origin.y);
        check(p.x == origin.x && p.y == origin.y,
              "D6 act_clamp_point keeps top-left corner unchanged");

        corner.x = origin.x + size.x - 1;
        corner.y = origin.y + size.y - 1;
        p = act_clamp_point(INT32_MAX, INT32_MAX);
        check(p.x == corner.x && p.y == corner.y,
              "D7 act_clamp_point(INT32_MAX, INT32_MAX) pinned to bottom-right");
    }

    /* ================= E. SendInput struct builders ================= */
    {
        INPUT ins[8];
        size_t n = 99;
        act_point_t origin, size;
        bool ok;
        bool bounds_ok = act_get_virtual_bounds(&origin, &size);
        DWORD move_flags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

        /* E1 left click at origin */
        ok = act_build_mouse_click(ins, 8, &n, origin, ACT_BTN_LEFT, 1);
        check(ok && n == 2 &&
              ins[0].type == INPUT_MOUSE &&
              (ins[0].mi.dwFlags & (move_flags | MOUSEEVENTF_LEFTDOWN)) ==
                  (move_flags | MOUSEEVENTF_LEFTDOWN) &&
              (ins[0].mi.dwFlags & MOUSEEVENTF_LEFTUP) == 0 &&
              ins[0].mi.dx >= 0 && ins[0].mi.dx <= 65535 &&
              ins[0].mi.dy >= 0 && ins[0].mi.dy <= 65535 &&
              ins[1].type == INPUT_MOUSE &&
              ins[1].mi.dwFlags == MOUSEEVENTF_LEFTUP,
              "E1 mouse click builds absolute LEFT down/up with move flags");

        /* E2 double middle click at center */
        if (bounds_ok) {
            act_point_t mid;
            mid.x = origin.x + size.x / 2;
            mid.y = origin.y + size.y / 2;
            ok = act_build_mouse_click(ins, 8, &n, mid, ACT_BTN_MIDDLE, 2);
            check(ok && n == 4 &&
                  ins[0].mi.dwFlags == (move_flags | MOUSEEVENTF_MIDDLEDOWN) &&
                  ins[1].mi.dwFlags == MOUSEEVENTF_MIDDLEUP &&
                  ins[2].mi.dwFlags == MOUSEEVENTF_MIDDLEDOWN &&
                  ins[3].mi.dwFlags == MOUSEEVENTF_MIDDLEUP,
                  "E2 double middle click builds 4 events with move on first only");
        } else {
            check(false, "E2 virtual bounds unavailable");
        }

        /* E3 right click flags */
        ok = act_build_mouse_click(ins, 8, &n, origin, ACT_BTN_RIGHT, 1);
        check(ok && n == 2 &&
              (ins[0].mi.dwFlags & MOUSEEVENTF_RIGHTDOWN) != 0 &&
              ins[1].mi.dwFlags == MOUSEEVENTF_RIGHTUP,
              "E3 right click uses RIGHTDOWN/RIGHTUP");

        /* E4 extreme coordinates normalize within 0..65535 */
        {
            act_point_t ext;
            ext.x = INT32_MAX;
            ext.y = INT32_MIN;
            ok = act_build_mouse_click(ins, 8, &n, ext, ACT_BTN_LEFT, 1);
            check(ok && n == 2 &&
                  ins[0].mi.dx >= 0 && ins[0].mi.dx <= 65535 &&
                  ins[0].mi.dy >= 0 && ins[0].mi.dy <= 65535,
                  "E4 extreme click coordinates normalize into 16-bit absolute range");
        }

        /* E5 invalid click counts / button / capacity / args */
        check(!act_build_mouse_click(ins, 8, &n, origin, ACT_BTN_LEFT, 0) && n == 0,
              "E5 mouse builder rejects click_count 0");
        check(!act_build_mouse_click(ins, 8, &n, origin, ACT_BTN_LEFT, 4) && n == 0,
              "E6 mouse builder rejects click_count above ACT_MAX_CLICKS");
        check(!act_build_mouse_click(ins, 1, &n, origin, ACT_BTN_LEFT, 1) && n == 0,
              "E7 mouse builder rejects insufficient capacity");
        check(!act_build_mouse_click(ins, 8, &n, origin, (act_button_t)9, 1) && n == 0,
              "E8 mouse builder rejects invalid button");
        check(!act_build_mouse_click(NULL, 8, &n, origin, ACT_BTN_LEFT, 1) && n == 0,
              "E9 mouse builder rejects NULL output buffer");
        check(!act_build_mouse_click(ins, 8, NULL, origin, ACT_BTN_LEFT, 1),
              "E10 mouse builder rejects NULL out_count");

        /* E11 unicode key down 'A' */
        ok = act_build_unicode_key(&ins[0], 2, &n, L'A', false);
        check(ok && n == 1 &&
              ins[0].type == INPUT_KEYBOARD &&
              ins[0].ki.wVk == 0 &&
              ins[0].ki.wScan == (WORD)L'A' &&
              ins[0].ki.dwFlags == KEYEVENTF_UNICODE,
              "E11 unicode key down encodes wVk=0, wScan=ch, KEYEVENTF_UNICODE");

        /* E12 unicode key up */
        ok = act_build_unicode_key(&ins[0], 2, &n, L'A', true);
        check(ok && n == 1 &&
              ins[0].ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP) &&
              ins[0].ki.wScan == (WORD)L'A',
              "E12 unicode key up adds KEYEVENTF_KEYUP");

        /* E13 surrogate code unit preserved */
        ok = act_build_unicode_key(&ins[0], 2, &n, (wchar_t)0xD83D, false);
        check(ok && n == 1 && ins[0].ki.wScan == (WORD)0xD83D &&
              ins[0].ki.dwFlags == KEYEVENTF_UNICODE,
              "E13 unicode surrogate code unit preserved in wScan");

        /* E14-E16 unicode rejects */
        check(!act_build_unicode_key(&ins[0], 2, &n, L'\0', false) && n == 0,
              "E14 unicode builder rejects NUL code unit");
        check(!act_build_unicode_key(&ins[0], 0, &n, L'A', false) && n == 0,
              "E15 unicode builder rejects zero capacity");
        check(!act_build_unicode_key(NULL, 2, &n, L'A', false) && n == 0,
              "E16 unicode builder rejects NULL output buffer");

        /* E17 chord Ctrl+Shift+Esc */
        {
            uint16_t keys[3] = { VK_CONTROL, VK_SHIFT, VK_ESCAPE };
            ok = act_build_key_chord(ins, 8, &n, keys, 3);
            check(ok && n == 6 &&
                  ins[0].type == INPUT_KEYBOARD &&
                  ins[0].ki.wVk == VK_CONTROL &&
                  ins[1].ki.wVk == VK_SHIFT &&
                  ins[2].ki.wVk == VK_ESCAPE &&
                  ins[3].ki.wVk == VK_ESCAPE &&
                  ins[4].ki.wVk == VK_SHIFT &&
                  ins[5].ki.wVk == VK_CONTROL &&
                  (ins[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0 &&
                  (ins[2].ki.dwFlags & KEYEVENTF_KEYUP) == 0 &&
                  (ins[3].ki.dwFlags & KEYEVENTF_KEYUP) != 0 &&
                  (ins[5].ki.dwFlags & KEYEVENTF_KEYUP) != 0,
                  "E17 key chord presses in order and releases in reverse");
        }

        /* E18 extended key flag for VK_LEFT */
        {
            uint16_t ext[1] = { VK_LEFT };
            DWORD both = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
            ok = act_build_key_chord(ins, 8, &n, ext, 1);
            check(ok && n == 2 &&
                  (ins[0].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0 &&
                  (ins[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0 &&
                  (ins[1].ki.dwFlags & both) == both,
                  "E18 extended VK_LEFT carries KEYEVENTF_EXTENDEDKEY down/up");
        }

        /* E19-E24 chord rejects */
        {
            uint16_t keys[3] = { VK_CONTROL, VK_SHIFT, VK_ESCAPE };
            uint16_t zero_key[2] = { VK_CONTROL, 0 };
            uint16_t nine[9];
            size_t z;
            for (z = 0; z < 9; ++z) nine[z] = (uint16_t)VK_F1;

            check(!act_build_key_chord(ins, 8, &n, keys, 0) && n == 0,
                  "E19 chord builder rejects zero keys");
            check(!act_build_key_chord(ins, 8, &n, nine, 9) && n == 0,
                  "E20 chord builder rejects more than ACT_MAX_CHORD_KEYS");
            check(!act_build_key_chord(ins, 5, &n, keys, 3) && n == 0,
                  "E21 chord builder rejects insufficient capacity");
            check(!act_build_key_chord(ins, 8, &n, zero_key, 2) && n == 0,
                  "E22 chord builder rejects zero virtual-key code");
            check(!act_build_key_chord(ins, 8, &n, NULL, 2) && n == 0,
                  "E23 chord builder rejects NULL key array");
            check(!act_build_key_chord(NULL, 8, &n, keys, 3) && n == 0,
                  "E24 chord builder rejects NULL output buffer");
        }
    }

    /* ================= F. payload validation through dry_run ================= */
    init_state(&st);
    req = make_req(st.epoch, now);

    cmd = make_text(ACT_TYPE_UNICODE, NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F1 type rejects NULL text");

    cmd = make_text(ACT_TYPE_UNICODE, L"");
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F2 type rejects empty text");

    cmd = make_text(ACT_TYPE_UNICODE, L"x");
    cmd.text_len = (size_t)ACT_MAX_TEXT_WCHARS + 1;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_TOO_LONG, "F3 type rejects declared length above max");

    cmd = make_text(ACT_TYPE_UNICODE, g_long_text);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_TOO_LONG, "F4 type rejects unterminated text above max");

    cmd = make_text(ACT_TYPE_UNICODE, L"abc");
    cmd.text_len = 3;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_OK, "F5 type accepts exact explicit text_len");

    cmd = make_text(ACT_TYPE_UNICODE, L"abc");
    cmd.text_len = 4; /* embedded NUL at index 3 */
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F6 type rejects embedded NUL in explicit text_len");

    cmd = make_text(ACT_PASTE_TEXT, NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F7 paste rejects NULL text");

    cmd = make_text(ACT_PASTE_TEXT, L"ok");
    cmd.text_len = (size_t)ACT_MAX_TEXT_WCHARS + 1;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_TOO_LONG, "F8 paste rejects oversized text");

    cmd = make_chord(NULL, 0);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F9 chord rejects zero keys");

    cmd = make_chord(NULL, 9);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_TOO_LONG, "F10 chord rejects more than max keys");

    {
        uint16_t bad[2] = { VK_CONTROL, 0 };
        cmd = make_chord(bad, 2);
        rc = act_execute(&st, &req, now, &cmd, true, &dec);
        check(rc == ACT_ERR_BAD_INPUT, "F11 chord rejects zero VK");
    }

    cmd = make_click(0, 0);
    cmd.click_count = 0;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F12 click rejects click_count 0");

    cmd = make_click(0, 0);
    cmd.click_count = 4;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F13 click rejects click_count above max");

    cmd = make_click(0, 0);
    cmd.button = (act_button_t)7;
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F14 click rejects invalid button");

    cmd = make_launch(NULL, NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F15 launch rejects NULL app path");

    cmd = make_launch(L"", NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_BAD_INPUT, "F16 launch rejects empty app path");

    cmd = make_launch(CMD_EXE, NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_DENIED && dec.verdict != SG_ALLOW,
          "F17 launch of System32 cmd.exe denied by launcher policy");

    cmd = make_launch(SAFE_TXT, NULL);
    rc = act_execute(&st, &req, now, &cmd, true, &dec);
    check(rc == ACT_ERR_LAUNCH, "F18 launch of non-exe path rejected");

    /* ================= H. gated pointer movement ================= */
    {
        act_point_t origin, size, point;
        INPUT input;
        size_t count = 99;
        bool have_bounds = act_get_virtual_bounds(&origin, &size);
        check(have_bounds, "H1 virtual bounds available");
        if (have_bounds) {
            point = origin;
            check(act_build_mouse_move(&input, 1, &count, point) && count == 1 &&
                  input.type == INPUT_MOUSE && input.mi.dx == 0 && input.mi.dy == 0 &&
                  input.mi.dwFlags == (MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK),
                  "H2 move emits only absolute motion");
            point.x = INT32_MAX;
            check(!act_build_mouse_move(&input, 1, &count, point) && count == 0,
                  "H3 out-of-bounds move rejected");
            check(!act_build_mouse_move(&input, 0, &count, origin) && count == 0,
                  "H4 insufficient capacity rejected");
            init_state(&st);
            req = make_req(st.epoch, now);
            cmd = make_click(origin.x, origin.y);
            cmd.kind = ACT_MOVE_ABS;
            check(act_execute(&st, &req, now, &cmd, true, &dec) == ACT_OK,
                  "H5 gated in-bounds move dry-run accepted");
            cmd.x = INT32_MAX;
            check(act_execute(&st, &req, now, &cmd, true, &dec) == ACT_ERR_BAD_INPUT,
                  "H6 dry-run rejects out-of-bounds move");
            cmd.x = origin.x;
            req.action = SG_ACT_READ_ONLY;
            check(act_execute(&st, &req, now, &cmd, true, &dec) == ACT_ERR_BAD_INPUT,
                  "H7 read-only request cannot move pointer");
        }
    }

    /* ================= G. RSS budget ================= */
    {
        size_t rss = sg_get_process_ram_bytes();
        printf("RSS bytes: %zu (limit %llu)\n", rss, (unsigned long long)SKYDIVE_MAX_RAM_BYTES);
        check(rss > 0 && (uint64_t)rss <= SKYDIVE_MAX_RAM_BYTES,
              "G1 process working set within 100 MB budget");
    }

    printf("\n%d/%d passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}
