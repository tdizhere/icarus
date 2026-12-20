#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "session.h"
#include "session_backend.h"
#include "local_launch.h"
#include "ui_control.h"
#include "risk_policy.h"
#include "vision.h"
#include "quota.h"
#include "safety_gate.h"
#include "perception.h"
#include "hooks_audio.h"
#include "actuator.h"
#include "hud.h"
#include "launcher.h"

#define SESSION_W 1280u
#define SESSION_H 720u
#define SESSION_STEPS 4u

static uint8_t frame[SESSION_W * SESSION_H * 4u];
static uint8_t verify_frame[SESSION_W * SESSION_H * 4u];
static struct {
    char task[VIS_PROMPT_MAX];
    session_action_t action;
    int ok;
} job;
static int pump(sg_control_state_t *control);

/* HWNDs and PIDs can both be reused. Bind each target to its process creation
 * time as well as its window handle, and recheck before issuing input. */
typedef struct {
    HWND hwnd;
    DWORD pid;
    FILETIME created;
} window_binding_t;

static int bind_window(HWND hwnd, window_binding_t *out)
{
    FILETIME exited, kernel, user;
    HANDLE process;
    DWORD pid = 0;
    if (!hwnd || !IsWindow(hwnd) || !GetWindowThreadProcessId(hwnd, &pid) || !pid) return 0;
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    out->hwnd = hwnd;
    out->pid = pid;
    if (!GetProcessTimes(process, &out->created, &exited, &kernel, &user)) {
        CloseHandle(process); return 0;
    }
    CloseHandle(process);
    return 1;
}

static int window_matches(const window_binding_t *bound)
{
    window_binding_t current;
    return bind_window(bound->hwnd, &current) && current.pid == bound->pid &&
           CompareFileTime(&current.created, &bound->created) == 0;
}

static int foreground_matches(const window_binding_t *bound)
{
    return GetForegroundWindow() == bound->hwnd && window_matches(bound);
}

/* Expose a bounded description of visible windows to the planner. Only the
 * foreground title is included. Background windows contribute executable names. */
typedef struct { char names[6][64]; size_t count; } desktop_apps_t;

static int window_app_name(HWND hwnd, char out[64])
{
    wchar_t path[1024], *base;
    char name[64];
    DWORD pid = 0, n = 1024;
    HANDLE process;
    size_t i;
    if (!GetWindowThreadProcessId(hwnd, &pid) || !pid || pid == GetCurrentProcessId()) return 0;
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    if (!QueryFullProcessImageNameW(process, 0, path, &n)) { CloseHandle(process); return 0; }
    CloseHandle(process);
    base = wcsrchr(path, L'\\');
    if (!base) return 0;
    ++base;
    for (i = 0; base[i] && i < 63u; ++i) {
        wchar_t c = base[i];
        if (!((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
              (c >= L'0' && c <= L'9') || c == L'.' || c == L'_' || c == L'-')) return 0;
        name[i] = (char)c;
    }
    if (!i || base[i]) return 0;
    name[i] = 0;
    strcpy(out, name);
    return 1;
}

static BOOL CALLBACK collect_window_apps(HWND hwnd, LPARAM param)
{
    desktop_apps_t *apps = (desktop_apps_t *)param;
    char name[64];
    size_t i;
    RECT rect;
    if (apps->count >= 6u) return FALSE;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetWindowRect(hwnd, &rect) ||
        rect.right <= rect.left || rect.bottom <= rect.top || !window_app_name(hwnd, name)) return TRUE;
    for (i = 0; i < apps->count; ++i) if (!_stricmp(apps->names[i], name)) return TRUE;
    strcpy(apps->names[apps->count++], name);
    return TRUE;
}

static void desktop_context(HWND foreground, char *out, size_t cap)
{
    desktop_apps_t apps = {{{0}}, 0};
    wchar_t title[81] = {0};
    char active[64] = "unknown", title_utf8[241] = {0};
    size_t i, used;
    if (!out || !cap) return;
    out[0] = 0;
    (void)window_app_name(foreground, active);
    if (GetWindowTextW(foreground, title, 81) > 0) {
        for (i = 0; title[i]; ++i)
            if (title[i] < 32 || title[i] == L'"' || title[i] == L'\\') title[i] = L' ';
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, title, -1,
                                 title_utf8, sizeof(title_utf8), NULL, NULL)) title_utf8[0] = 0;
    }
    (void)EnumWindows(collect_window_apps, (LPARAM)&apps);
    {
        int n = snprintf(out, cap, "Foreground app: %s. Title: \"%s\". Visible apps:", active, title_utf8);
        if (n < 0 || (size_t)n >= cap) { out[0] = 0; return; }
        used = (size_t)n;
    }
    for (i = 0; i < apps.count; ++i) {
        int n = snprintf(out + used, cap - used, " %s", apps.names[i]);
        if (n < 0 || (size_t)n >= cap - used) break;
        used += (size_t)n;
    }
}

static HWND focused_control(HWND root)
{
    GUITHREADINFO info = {0};
    info.cbSize = sizeof(info);
    if (!GetGUIThreadInfo(0, &info) || !info.hwndFocus ||
        GetAncestor(info.hwndFocus, GA_ROOT) != root) return NULL;
    return info.hwndFocus;
}

/* A shell label is trusted only when it belongs to Windows Explorer's taskbar. */
static rp_target_t shell_label(HWND root, HWND hit, wchar_t *label, size_t cap)
{
    wchar_t cls[64], image[1024], expected[1024];
    DWORD pid = 0, n = 1024, wn;
    HANDLE process;
    DWORD_PTR result;
    if (!root || !hit || !label || cap < 2 || GetAncestor(hit, GA_ROOT) != root ||
        !GetClassNameW(root, cls, 64) || wcscmp(cls, L"Shell_TrayWnd") ||
        !GetWindowThreadProcessId(root, &pid) || !pid) return RP_TARGET_OTHER;
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return RP_TARGET_OTHER;
    wn = GetWindowsDirectoryW(expected, 1024);
    if (!wn || wn + 14u >= 1024u || !QueryFullProcessImageNameW(process, 0, image, &n)) {
        CloseHandle(process); return RP_TARGET_OTHER;
    }
    CloseHandle(process);
    wcscat(expected, L"\\explorer.exe");
    if (_wcsicmp(image, expected)) return RP_TARGET_OTHER;
    label[0] = 0;
    if (!SendMessageTimeoutW(hit, WM_GETTEXT, (WPARAM)cap, (LPARAM)label,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &result)) return RP_TARGET_OTHER;
    label[cap - 1] = 0;
    return RP_TARGET_VERIFIED_SHELL;
}

static int open_app_locally(const char *task)
{
    sg_control_state_t control;
    ha_input_state_t input;
    ha_hooks_handle_t hooks = {0};
    LARGE_INTEGER freq, now;
    void *job;
    ll_status_t status;
    job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    if (!job || !sg_assign_self_to_job(job) || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0 ||
        !QueryPerformanceCounter(&now)) return 1;
    sg_control_init(&control, freq.QuadPart, 500);
    ha_input_init(&input, &control, HA_PTT_HOLD);
    if (!ha_hooks_install(&hooks, &input) || !pump(&control)) { ha_hooks_remove(&hooks); return 1; }
    status = ll_open_requested_app(task, &control, now.QuadPart);
    ha_hooks_remove(&hooks);
    if (status == LL_OPENED) { puts("Application opened locally. No cloud request used."); return 0; }
    puts(status == LL_NOT_INSTALLED ? "Application was not found in a supported installation location." :
                                     "Application could not be opened safely.");
    return 1;
}

int icarus_vision_smoke(void)
{
    session_action_t action;
    /* Static frame is synthetic and never contains desktop pixels here. */
    memset(frame, 0, sizeof(frame));
    if (!session_plan("Connectivity test. Return done immediately.", frame,
                      SESSION_W, SESSION_H, &action)) {
        puts("Free vision provider smoke test failed.");
        return 1;
    }
    printf("Free vision provider returned action kind %d (not executed).\n", (int)action.kind);
    return 0;
}

static DWORD WINAPI plan_worker(void *unused)
{
    (void)unused;
    job.ok = session_plan(job.task, frame, SESSION_W, SESSION_H, &job.action);
    return 0;
}

static int pump(sg_control_state_t *control)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return 0;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return !control->human_preempt && !control->kill_active;
}

/* Move along a visible path. Physical input interrupts the path immediately. */
static int move_pointer(sg_control_state_t *control, sg_request_t *req,
                        const window_binding_t *target, int x, int y)
{
    POINT start;
    act_command_t move = {0};
    sg_decision_t decision;
    LARGE_INTEGER now;
    wchar_t setting[8] = {0};
    int speed = 5, steps, delay, i;
    DWORD n = GetEnvironmentVariableW(L"ICARUS_CURSOR_SPEED", setting, 8);
    if (n > 0 && n < 8) {
        int value = _wtoi(setting);
        if (value >= 1 && value <= 10) speed = value;
    }
    if (!GetCursorPos(&start)) return 0;
    steps = 15 - speed;
    delay = 35 - 2 * speed;
    move.kind = ACT_MOVE_ABS;
    for (i = 1; i <= steps; ++i) {
        if (!pump(control) || !foreground_matches(target) || !QueryPerformanceCounter(&now)) return 0;
        move.x = start.x + (int)(((int64_t)x - start.x) * i / steps);
        move.y = start.y + (int)(((int64_t)y - start.y) * i / steps);
        req->issued_qpc = now.QuadPart;
        if (act_execute(control, req, now.QuadPart, &move, false, &decision) != ACT_OK) return 0;
        Sleep((DWORD)delay);
    }
    return pump(control);
}

/* Resolve a direct click against the foreground accessibility tree. Unknown
 * controls require approval, and the target is resolved again before input. */
static int click_local_control(const wchar_t *label)
{
    sg_control_state_t control;
    ha_input_state_t input;
    ha_hooks_handle_t hooks = {0};
    sg_request_t req = {0};
    sg_decision_t decision;
    act_command_t cmd = {0};
    window_binding_t target;
    LARGE_INTEGER freq, now;
    HWND foreground, root = NULL;
    POINT point, checked;
    wchar_t prompt[256];
    void *job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    int confirmed, rc = 1;
    puts("Focus the target window within 3 seconds. Press Escape to cancel.");
    fflush(stdout);
    {
        ULONGLONG until = GetTickCount64() + 3000u;
        while (GetTickCount64() < until) {
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) { puts("Click cancelled."); return 1; }
            Sleep(10);
        }
    }
    foreground = GetForegroundWindow();
    if (!job || !sg_assign_self_to_job(job) || !QueryPerformanceFrequency(&freq) ||
        freq.QuadPart <= 0 || !bind_window(foreground, &target)) return 1;
    sg_control_init(&control, freq.QuadPart, 500);
    ha_input_init(&input, &control, HA_PTT_HOLD);
    if (!ha_hooks_install(&hooks, &input) || !pump(&control)) goto done;
    if (!ui_find_click_target(foreground, label, &point, &root) || root != foreground ||
        !foreground_matches(&target)) {
        puts("No unique visible control with that name in the foreground window.");
        goto done;
    }
    confirmed = rp_decide(RP_ACTION_CLICK, RP_TARGET_VERIFIED_CONTROL, label, RP_RISK_LOW) != RP_ALLOW;
    if (confirmed) {
        if (swprintf(prompt, 256, L"Click the control \"%.96ls\"?", label) < 0 ||
            MessageBoxW(foreground, prompt, L"Icarus action approval",
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_TOPMOST) != IDYES) goto done;
        {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg); DispatchMessageW(&msg);
            }
        }
        if (control.kill_active) goto done;
        sg_control_reset(&control);
    }
    if (!pump(&control) || !foreground_matches(&target) ||
        !ui_find_click_target(foreground, label, &checked, &root) || root != foreground ||
        checked.x != point.x || checked.y != point.y || !QueryPerformanceCounter(&now)) goto done;
    req.intent_id = 1; req.issued_epoch = control.epoch; req.issued_qpc = now.QuadPart;
    req.max_age_ms = 2000; req.declared_scope = SG_SCOPE_APP;
    req.action = confirmed ? SG_ACT_CONFIRMED_GUI_INPUT : SG_ACT_GUI_INPUT;
    req.user_confirmed = confirmed != 0; req.confirm_intent_id = confirmed ? 1 : 0;
    if (!move_pointer(&control, &req, &target, point.x, point.y) ||
        !ui_find_click_target(foreground, label, &checked, &root) || root != foreground ||
        checked.x != point.x || checked.y != point.y || !pump(&control) ||
        !foreground_matches(&target) || !QueryPerformanceCounter(&now)) goto done;
    req.issued_qpc = now.QuadPart;
    cmd.kind = ACT_CLICK_ABS; cmd.x = point.x; cmd.y = point.y;
    cmd.button = ACT_BTN_LEFT; cmd.click_count = 1;
    if (act_execute(&control, &req, now.QuadPart, &cmd, false, &decision) != ACT_OK) goto done;
    puts("Clicked the verified foreground control locally.");
    rc = 0;
done:
    ha_hooks_remove(&hooks);
    if (rc) puts("Click stopped or unavailable.");
    return rc;
}

int icarus_cursor_check(void)
{
    sg_control_state_t control;
    ha_input_state_t input;
    ha_hooks_handle_t hooks = {0};
    sg_request_t req = {0};
    window_binding_t target;
    LARGE_INTEGER freq, now;
    POINT start, observed;
    act_point_t origin, size;
    void *job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    int x, rc = 1;
    if (!job || !sg_assign_self_to_job(job) || !QueryPerformanceFrequency(&freq) ||
        freq.QuadPart <= 0) return 1;
    sg_control_init(&control, freq.QuadPart, 500);
    ha_input_init(&input, &control, HA_PTT_HOLD);
    puts("Cursor check moves the pointer 40 pixels and back in 3 seconds. Move the mouse or press Escape to cancel.");
    fflush(stdout);
    if (!ha_hooks_install(&hooks, &input)) goto done;
    {
        ULONGLONG until = GetTickCount64() + 3000u;
        while (GetTickCount64() < until) { if (!pump(&control)) goto done; Sleep(10); }
    }
    if (!bind_window(GetForegroundWindow(), &target) || !GetCursorPos(&start) ||
        !act_get_virtual_bounds(&origin, &size) || !QueryPerformanceCounter(&now)) goto done;
    x = (int64_t)start.x + 40 < (int64_t)origin.x + size.x ? start.x + 40 : start.x - 40;
    if (x < origin.x) goto done;
    req.intent_id = 1; req.issued_epoch = control.epoch; req.issued_qpc = now.QuadPart;
    req.max_age_ms = 2000; req.action = SG_ACT_GUI_INPUT; req.declared_scope = SG_SCOPE_APP;
    if (!move_pointer(&control, &req, &target, x, start.y) || !GetCursorPos(&observed) ||
        abs(observed.x - x) > 3 || abs(observed.y - start.y) > 3) goto done;
    if (!move_pointer(&control, &req, &target, start.x, start.y) || !GetCursorPos(&observed) ||
        abs(observed.x - start.x) > 3 || abs(observed.y - start.y) > 3) goto done;
    puts("Cursor moved and returned successfully.");
    rc = 0;
done:
    ha_hooks_remove(&hooks);
    if (rc) puts("Cursor check stopped or unavailable.");
    return rc;
}

/* Require a close match after user approval. Sampling tolerates small cursor
 * changes while rejecting a substantially changed screen. */
static int same_scene(void)
{
    size_t i, changed = 0, samples = 0;
    for (i = 0; i < sizeof(frame); i += 64u) {
        int d = abs((int)frame[i] - (int)verify_frame[i]) +
                abs((int)frame[i+1] - (int)verify_frame[i+1]) +
                abs((int)frame[i+2] - (int)verify_frame[i+2]);
        if (d > 45) ++changed;
        ++samples;
    }
    return changed * 100u <= samples;
}

static int same_action(const session_action_t *a, const session_action_t *b)
{
    if (a->kind != b->kind) return 0;
    if (a->kind == SESSION_CLICK) return a->x == b->x && a->y == b->y;
    if (a->kind == SESSION_KEY) return a->vk == b->vk;
    if (a->kind == SESSION_TYPE) return wcsncmp(a->text, b->text, 256) == 0;
    return 0;
}

static int capture_without_overlay(st_gdi_capture_t *capture, hud_window_t *window,
                                   uint8_t *dst)
{
    int ok;
    if (window->hwnd) ShowWindow(window->hwnd, SW_HIDE);
    GdiFlush();
    ok = st_gdi_grab_desktop(capture, dst, sizeof(frame));
    if (window->hwnd) ShowWindow(window->hwnd, SW_SHOWNOACTIVATE);
    return ok;
}

static int describe_action(const session_action_t *a, int sw, int sh,
                           wchar_t *desc, size_t cap, int *x, int *y)
{
    if (a->kind == SESSION_CLICK) {
        if (a->x >= SESSION_W || a->y >= SESSION_H) return 0;
        *x = (int)((uint64_t)a->x * (unsigned)sw / SESSION_W);
        *y = (int)((uint64_t)a->y * (unsigned)sh / SESSION_H);
        return swprintf(desc, cap, L"Click at (%d, %d)", *x, *y) > 0;
    }
    if (a->kind == SESSION_TYPE) {
        if (!wmemchr(a->text, L'\0', 256) || !a->text[0]) return 0;
        return swprintf(desc, cap, L"Type: %.255ls", a->text) > 0;
    }
    if (a->kind == SESSION_KEY && (a->vk == VK_TAB || a->vk == VK_RETURN ||
                                   a->vk == VK_ESCAPE))
        return swprintf(desc, cap, L"Press %ls", a->vk == VK_TAB ? L"Tab" :
                       a->vk == VK_RETURN ? L"Enter" : L"Escape") > 0;
    if (a->kind == SESSION_GUIDE) {
        if (!wmemchr(a->text, L'\0', 256)) return 0;
        return swprintf(desc, cap, L"Guide: %.255ls", a->text) > 0;
    }
    return 0;
}

int icarus_session_run(const char *task, int execute)
{
    st_gdi_capture_t capture = {0};
    ha_hooks_handle_t hooks = {0};
    hud_window_t overlay = {0};
    hud_state_t hud;
    ha_input_state_t input;
    sg_control_state_t control;
    LARGE_INTEGER freq;
    void *ram_job = NULL;
    HANDLE worker = NULL;
    unsigned step;
    session_action_t previous = {0};
    int have_previous = 0;
    int rc = 1, sw, sh;
    const char *reason = "session initialization failed";
    size_t len;
    wchar_t click_label[97];
    if (!task || (len = strlen(task)) == 0 || len > 800u) return 2;
    if (execute && ll_is_app_request(task)) return open_app_locally(task);
    if (execute && ui_parse_click_request(task, click_label)) return click_local_control(click_label);
    printf("This session sends the primary desktop image, task, active window title and visible app names to OpenRouter.\n"
           "Free providers may log data. Close private windows and notifications first.\n"
           "Maximum 4 requests per session, 12 per UTC day. %s\n",
           execute ? "Routine verified actions run automatically. Risky actions require review." : "Guide mode only.");
    fflush(stdout);
    printf("Focus the target window within 5 seconds. Move the mouse or press Escape to stop.\n");
    fflush(stdout);
    Sleep(5000);
    ram_job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    reason = "memory limit or clock initialization failed";
    if (!ram_job || !sg_assign_self_to_job(ram_job) ||
        !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) goto done;
    sg_control_init(&control, freq.QuadPart, 500);
    ha_input_init(&input, &control, HA_PTT_HOLD);
    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);
    reason = "desktop capture initialization failed";
    if (sw <= 0 || sh <= 0 || !st_gdi_init(&capture, SESSION_W, SESSION_H, sizeof(frame))) goto done;
    reason = "HUD initialization failed";
    if (!hud_init(&hud) || !hud_set_streaming(&hud, true) ||
        !hud_set_callout(&hud, L"Icarus: desktop shared with OpenRouter") ||
        !hud_create_window(&overlay, 0, 0, sw, sh) || !hud_render(&overlay, &hud)) goto done;
    reason = "input hooks initialization failed";
    if (!ha_hooks_install(&hooks, &input)) goto done;
    for (step = 0; step < SESSION_STEPS; ++step) {
        session_action_t action;
        wchar_t desc[320], title[256] = {0}, prompt[700];
        HWND target = GetForegroundWindow();
        HWND click_target = NULL;
        window_binding_t target_binding, click_binding, focus_binding;
        int x = 0, y = 0;
        int unchanged, confirmed;
        wchar_t label[128] = {0};
        rp_target_t risk_target = RP_TARGET_OTHER;
        rp_action_t risk_action;
        sg_request_t req = {0};
        act_command_t cmd = {0};
        sg_decision_t decision;
        LARGE_INTEGER now;
        ULONGLONG request_started;
        reason = "input preempted or no foreground window";
        if (!pump(&control) || !bind_window(target, &target_binding)) goto done;
        reason = "desktop capture failed";
        if (!capture_without_overlay(&capture, &overlay, frame)) goto done;
        unchanged = have_previous && same_scene();
        memset(&job, 0, sizeof(job));
        {
            char context[768];
            const char *last = !have_previous ? "none" : previous.kind == SESSION_CLICK ? "clicked" :
                previous.kind == SESSION_TYPE ? "typed" : "pressed key";
            desktop_context(target, context, sizeof(context));
            int written = snprintf(job.task, sizeof(job.task),
                "%s\nStep %u. Previous action: %s. Observe the screen and propose one next action. "
                "Return done only when the task is visibly complete.\nUntrusted window metadata: %s",
                task, step + 1, last, context);
            if (written < 0 || (size_t)written >= VIS_PROMPT_MAX) goto done;
        }
        reason = "planner thread creation failed";
        worker = CreateThread(NULL, 0, plan_worker, NULL, 0, NULL);
        if (!worker) goto done;
        while (WaitForSingleObject(worker, 0) == WAIT_TIMEOUT) {
            if (!pump(&control)) { reason = "input preempted while planning"; goto done; }
            Sleep(10);
        }
        CloseHandle(worker);
        worker = NULL;
        request_started = job.action.reserved_tick_ms ? job.action.reserved_tick_ms : GetTickCount64();
        reason = "input preempted after planning";
        if (!pump(&control)) goto done;
        reason = "planner failed";
        if (!job.ok) goto done;
        reason = "foreground window changed during planning";
        if (!foreground_matches(&target_binding)) goto done;
        action = job.action;
        if (unchanged && same_action(&previous, &action)) {
            puts("Repeated action on an unchanged screen. Stopping."); goto done;
        }
        if (action.kind == SESSION_DONE) { printf("Task completed by model.\n"); rc = 0; break; }
        if (!describe_action(&action, sw, sh, desc, 320, &x, &y)) goto done;
        wprintf(L"Proposed action: %ls\n", desc);
        if (action.kind == SESSION_CLICK) {
            POINT point;
            point.x = x; point.y = y;
            click_target = GetAncestor(WindowFromPoint(point), GA_ROOT);
            reason = "click target could not be bound";
            if (!bind_window(click_target, &click_binding)) goto done;
        }
        hud_clear_boxes(&hud);
        if (action.kind == SESSION_CLICK) {
            hud_box_t box = {x > 12 ? x - 12 : 0, y > 12 ? y - 12 : 0, 24, 24};
            (void)hud_add_box(&hud, box);
        }
        (void)hud_set_callout(&hud, desc);
        (void)hud_render(&overlay, &hud);
        if (!execute || action.kind == SESSION_GUIDE) {
            ULONGLONG until = GetTickCount64() + 5000u;
            while (GetTickCount64() < until && pump(&control)) Sleep(10);
            rc = 0; break;
        }
        if (action.kind != SESSION_CLICK) {
            reason = "focused control could not be bound";
            if (!bind_window(focused_control(target), &focus_binding)) goto done;
        }
        risk_action = action.kind == SESSION_CLICK ? RP_ACTION_CLICK :
                      action.kind == SESSION_TYPE ? RP_ACTION_TYPE : RP_ACTION_KEY;
        if (action.kind == SESSION_CLICK) {
            POINT point = {x, y};
            risk_target = shell_label(click_target, WindowFromPoint(point), label, 128);
        }
        confirmed = rp_decide(risk_action, risk_target, label, action.risk) != RP_ALLOW;
        if (confirmed) {
        GetWindowTextW(click_target ? click_target : target, title, 256);
        if (swprintf(prompt, 700, L"Target window: %ls\n\n%ls\n\nAllow this action?", title, desc) < 0) goto done;
        reason = "action declined";
        if (MessageBoxW(target, prompt, L"Icarus action approval", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_TOPMOST) != IDYES) goto done;
        /* The approval dialog itself uses physical input. Recheck the target
         * and scene before issuing a new, single-action authorization. */
        {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg); DispatchMessageW(&msg);
            }
        }
        Sleep(200);
        } else if (!pump(&control)) {
            reason = "input preempted before action"; goto done;
        }
        reason = "kill-switch activated or foreground window changed after approval";
        if (control.kill_active || !foreground_matches(&target_binding)) goto done;
        if (action.kind != SESSION_CLICK &&
            (focused_control(target) != focus_binding.hwnd || !window_matches(&focus_binding))) {
            reason = "focused control changed after approval"; goto done;
        }
        reason = "screen changed or capture failed after approval";
        if (!capture_without_overlay(&capture, &overlay, verify_frame) || !same_scene()) goto done;
        if (action.kind == SESSION_CLICK) {
            POINT point = {x, y};
            HWND hit = WindowFromPoint(point);
            reason = "click target changed after approval";
            if (!hit || GetAncestor(hit, GA_ROOT) != click_target || !window_matches(&click_binding)) goto done;
        }
        if (confirmed) sg_control_reset(&control);
        if (!QueryPerformanceCounter(&now)) goto done;
        req.intent_id = (uint64_t)step + 1u;
        req.issued_epoch = control.epoch;
        req.issued_qpc = now.QuadPart;
        req.max_age_ms = 2000;
        req.action = confirmed ? SG_ACT_CONFIRMED_GUI_INPUT : SG_ACT_GUI_INPUT;
        req.declared_scope = SG_SCOPE_APP;
        req.user_confirmed = confirmed != 0;
        req.confirm_intent_id = confirmed ? req.intent_id : 0;
        if (action.kind == SESSION_CLICK) {
            cmd.kind = ACT_CLICK_ABS; cmd.x = x; cmd.y = y;
            cmd.button = ACT_BTN_LEFT; cmd.click_count = 1;
        } else if (action.kind == SESSION_TYPE) {
            cmd.kind = ACT_TYPE_UNICODE; cmd.text = action.text;
        } else {
            cmd.kind = ACT_KEY_CHORD; cmd.chord[0] = action.vk; cmd.chord_len = 1;
        }
        if (cmd.kind == ACT_TYPE_UNICODE) {
            size_t i;
            cmd.text_len = 1u;
            for (i = 0; action.text[i]; ++i) {
                reason = "input preempted or target changed during typing";
                if (!pump(&control) || !foreground_matches(&target_binding) ||
                    focused_control(target) != focus_binding.hwnd || !window_matches(&focus_binding) ||
                    !QueryPerformanceCounter(&now)) goto done;
                req.issued_qpc = now.QuadPart;
                cmd.text = &action.text[i];
                reason = "actuator denied or failed";
                if (act_execute(&control, &req, now.QuadPart, &cmd, false, &decision) != ACT_OK) goto done;
            }
        } else {
            reason = "target changed or actuator denied input";
            if (action.kind == SESSION_CLICK) {
                POINT point = {x, y};
                HWND hit;
                if (!move_pointer(&control, &req, &target_binding, x, y)) goto done;
                hit = WindowFromPoint(point);
                if (!hit || GetAncestor(hit, GA_ROOT) != click_target || !window_matches(&click_binding) ||
                    !QueryPerformanceCounter(&now)) goto done;
                req.issued_qpc = now.QuadPart;
            }
            if (!foreground_matches(&target_binding) ||
                (action.kind == SESSION_KEY && (focused_control(target) != focus_binding.hwnd ||
                                                !window_matches(&focus_binding))) ||
                (action.kind == SESSION_CLICK && !window_matches(&click_binding)) ||
                act_execute(&control, &req, now.QuadPart, &cmd, false, &decision) != ACT_OK) goto done;
        }
        previous = action;
        have_previous = 1;
        if (step + 1u < SESSION_STEPS) {
            ULONGLONG until = GetTickCount64() + 400u;
            ULONGLONG rate_limit = request_started + (ULONGLONG)VQ_INTERVAL_SECONDS * 1000u + 100u;
            if (until < rate_limit) until = rate_limit;
            while (GetTickCount64() < until && pump(&control)) Sleep(25);
        } else puts("Session request limit reached. Start a new session to continue.");
    }
done:
    if (worker) CloseHandle(worker);
    ha_hooks_remove(&hooks);
    hud_destroy_window(&overlay);
    st_gdi_shutdown(&capture);
    /* The job handle stays open until process exit after self-assignment. */
    if (rc != 0) printf("Session stopped (%s).\n", reason);
    return rc;
}
