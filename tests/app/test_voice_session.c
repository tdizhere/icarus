/* Interactive integration test. The planner is a local stub; no network is linked. */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "voice.h"
#include "session_backend.h"

static HWND window, edit;
static unsigned plans;
static HANDLE ready;

static LRESULT CALLBACK fixture_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP + 1) { SetFocus(edit); return 0; }
    if (msg == WM_SETFOCUS && edit) { SetFocus(edit); return 0; }
    if (msg == WM_ACTIVATE && LOWORD(wp) != WA_INACTIVE && edit) SetFocus(edit);
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI fixture_thread(void *unused)
{
    WNDCLASSW wc = {0};
    MSG msg;
    (void)unused;
    wc.lpfnWndProc = fixture_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"IcarusVoiceFixture";
    if (!RegisterClassW(&wc)) { SetEvent(ready); return 1; }
    window = CreateWindowExW(0, wc.lpszClassName, L"Icarus voice integration fixture", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              CW_USEDEFAULT, CW_USEDEFAULT, 640, 360, NULL, NULL, wc.hInstance, NULL);
    if (window) edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE,
                           20, 40, 550, 220, window, NULL, wc.hInstance, NULL);
    SetEvent(ready);
    if (!window || !edit) { if (window) DestroyWindow(window); return 1; }
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

int session_plan(const char *task, const uint8_t *pixels, unsigned width,
                 unsigned height, session_action_t *out)
{
    (void)pixels; (void)width; (void)height;
    memset(out, 0, sizeof(*out));
    /* Never offer input to any window outside this test fixture. */
    if (GetForegroundWindow() != window) { puts("Fixture lost foreground focus."); return 0; }
    if (!strstr(task, "hello") || !strstr(task, "editor")) { puts("Fixture task did not match."); return 0; }
    if (plans++ == 0) {
        out->kind = SESSION_TYPE;
        wcscpy(out->text, L"hello");
    } else out->kind = SESSION_DONE;
    return 1;
}

static VOID CALLBACK approve_fixture(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    HWND dialog;
    DWORD pid = 0;
    (void)hwnd; (void)msg; (void)id; (void)time;
    dialog = FindWindowW(L"#32770", L"Icarus action approval");
    if (dialog && GetWindowThreadProcessId(dialog, &pid) && pid == GetCurrentProcessId())
        PostMessageW(dialog, WM_COMMAND, IDYES, 0);
}

int main(int argc, char **argv)
{
    wchar_t wav[1024], actual[64] = {0};
    UINT_PTR timer;
    HANDLE ui;
    HWND foreground;
    DWORD foreground_thread;
    BOOL attached = FALSE;
    int rc;
    if (argc != 2 || !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, argv[1], -1, wav, 1024)) return 2;
    ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ready) return 1;
    ui = CreateThread(NULL, 0, fixture_thread, NULL, 0, NULL);
    if (!ui) { CloseHandle(ready); return 1; }
    WaitForSingleObject(ready, 10000);
    CloseHandle(ready);
    if (!window || !edit) { WaitForSingleObject(ui, 1000); CloseHandle(ui); return 1; }
    foreground = GetForegroundWindow();
    foreground_thread = GetWindowThreadProcessId(foreground, NULL);
    if (foreground_thread && foreground_thread != GetCurrentThreadId())
        attached = AttachThreadInput(GetCurrentThreadId(), foreground_thread, TRUE);
    BringWindowToTop(window); SetForegroundWindow(window); PostMessageW(window, WM_APP + 1, 0, 0);
    if (attached) AttachThreadInput(GetCurrentThreadId(), foreground_thread, FALSE);
    timer = SetTimer(NULL, 0, 100, approve_fixture);
    if (GetForegroundWindow() != window || !timer) {
        if (timer) KillTimer(NULL, timer);
        PostMessageW(window, WM_CLOSE, 0, 0); WaitForSingleObject(ui, 1000); CloseHandle(ui);
        puts("Interactive fixture could not acquire focus."); return 1;
    }
    /* A dummy credential permits the voice entry preflight. No HTTP code is linked. */
    SetEnvironmentVariableA("OPENROUTER_API_KEY", "sk-or-v1-local-test-only");
    rc = icarus_voice_run(1, wav, 0);
    GetWindowTextW(edit, actual, 64);
    KillTimer(NULL, timer);
    PostMessageW(window, WM_CLOSE, 0, 0);
    WaitForSingleObject(ui, 2000); CloseHandle(ui);
    if (rc || wcscmp(actual, L"hello") || plans != 2) {
        printf("Fixture result: session=%d, text length=%u, plans=%u\n", rc, (unsigned)wcslen(actual), plans);
        puts("Voice-to-GUI integration: FAIL"); return 1;
    }
    puts("Voice-to-GUI integration: PASS (local test planner, real gated input)");
    return 0;
}
