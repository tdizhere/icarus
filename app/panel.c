#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <wchar.h>
#include "panel.h"

enum { ID_TASK = 100, ID_GUIDE, ID_EXECUTE, ID_VGUIDE, ID_VEXECUTE, ID_STOP,
       ID_LOG, ID_STATUS, TIMER_POLL = 1 };
static HWND panel_window, task_box, guide_button, execute_button, voice_guide_button;
static HWND voice_execute_button, stop_button, log_box, status_label;
static HANDLE child, output_read;

static HWND control(HWND parent, const wchar_t *class_name, const wchar_t *text,
                    DWORD style, int id)
{
    HWND h = CreateWindowExW(!wcscmp(class_name, L"EDIT") ? WS_EX_CLIENTEDGE : 0,
        class_name, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
        parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (h) SendMessageW(h, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return h;
}

static void running_state(int running)
{
    EnableWindow(task_box, !running);
    EnableWindow(guide_button, !running);
    EnableWindow(execute_button, !running);
    EnableWindow(voice_guide_button, !running);
    EnableWindow(voice_execute_button, !running);
    EnableWindow(stop_button, running);
    SetWindowTextW(status_label, running ? L"Session running. Move the mouse or press Esc to interrupt." :
                                         L"Ready");
}

static void log_text(const wchar_t *text)
{
    if (!log_box || !text) return;
    if (GetWindowTextLengthW(log_box) > 16000) SetWindowTextW(log_box, L"");
    SendMessageW(log_box, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(log_box, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageW(log_box, EM_SCROLLCARET, 0, 0);
}

/* Quote one argument according to the Windows C runtime parsing rules. */
static int quote_arg(const wchar_t *src, wchar_t *dst, size_t cap, size_t *pos)
{
    size_t p = *pos;
    if (p + 2 >= cap) return 0;
    dst[p++] = L'"';
    while (*src) {
        size_t slashes = 0, count;
        while (*src == L'\\') { ++slashes; ++src; }
        count = (*src == L'"' || !*src) ? slashes * 2 : slashes;
        if (p + count + 3 >= cap) return 0;
        while (count--) dst[p++] = L'\\';
        if (!*src) break;
        if (*src == L'"') dst[p++] = L'\\';
        dst[p++] = *src++;
    }
    dst[p++] = L'"'; dst[p] = 0; *pos = p;
    return 1;
}

static void close_session(void)
{
    if (child) { CloseHandle(child); child = NULL; }
    if (output_read) { CloseHandle(output_read); output_read = NULL; }
    running_state(0);
    if (panel_window && IsIconic(panel_window)) ShowWindow(panel_window, SW_SHOWNOACTIVATE);
}

static void poll_session(void)
{
    char bytes[2048];
    wchar_t wide[2048];
    DWORD avail, got;
    int rounds = 0;
    if (!child) return;
    while (output_read && rounds++ < 8 &&
           PeekNamedPipe(output_read, NULL, 0, NULL, &avail, NULL) && avail) {
        DWORD want = avail < sizeof(bytes) - 1 ? avail : (DWORD)sizeof(bytes) - 1;
        if (!ReadFile(output_read, bytes, want, &got, NULL) || !got) break;
        bytes[got] = 0;
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, -1, wide, 2048) &&
            !MultiByteToWideChar(CP_ACP, 0, bytes, -1, wide, 2048)) continue;
        log_text(wide);
    }
    if (WaitForSingleObject(child, 0) == WAIT_OBJECT_0) {
        DWORD code = 1;
        wchar_t message[96];
        GetExitCodeProcess(child, &code);
        swprintf(message, 96, L"\r\nSession ended (exit %lu).\r\n", (unsigned long)code);
        log_text(message);
        close_session();
    }
}

static void start_session(const wchar_t *mode, int needs_task)
{
    wchar_t exe[32768], command[34000], task[801];
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE write_pipe = NULL, null_input = INVALID_HANDLE_VALUE;
    size_t pos = 0;
    DWORD len;
    if (child) return;
    task[0] = 0;
    if (needs_task) {
        int n, i;
        GetWindowTextW(task_box, task, 801);
        n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, task, -1, NULL, 0, NULL, NULL);
        if (n <= 1 || n > 801) { log_text(L"Enter a task of at most 800 UTF-8 bytes.\r\n"); return; }
        for (i = 0; task[i]; ++i) {
            if (task[i] < 32) { log_text(L"Control characters are not allowed.\r\n"); return; }
        }
    }
    len = GetModuleFileNameW(NULL, exe, 32768);
    if (!len || len >= 32768 || !quote_arg(exe, command, 34000, &pos)) goto failed;
    command[pos++] = L' ';
    if (!quote_arg(mode, command, 34000, &pos)) goto failed;
    if (needs_task) {
        command[pos++] = L' ';
        if (!quote_arg(task, command, 34000, &pos)) goto failed;
    }
    if (!CreatePipe(&output_read, &write_pipe, &sa, 0)) goto failed;
    if (!SetHandleInformation(output_read, HANDLE_FLAG_INHERIT, 0)) goto failed;
    null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (null_input == INVALID_HANDLE_VALUE) goto failed;
    ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = null_input; si.hStdOutput = write_pipe; si.hStdError = write_pipe;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exe, command, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) goto failed;
    child = pi.hProcess;
    CloseHandle(pi.hThread);
    CloseHandle(write_pipe);
    CloseHandle(null_input);
    running_state(1);
    if (needs_task) {
        log_text(L"Session started. Close private windows before desktop sharing.\r\n");
    } else {
        log_text(L"Listening locally. Speak your task within 25 seconds.\r\n");
        SetWindowTextW(status_label, L"Listening for your task...");
    }
    if (panel_window) ShowWindow(panel_window, SW_MINIMIZE);
    return;
failed:
    if (write_pipe) CloseHandle(write_pipe);
    if (null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
    if (output_read) { CloseHandle(output_read); output_read = NULL; }
    log_text(L"Could not start the session.\r\n");
}

static int stop_session(void)
{
    if (child && WaitForSingleObject(child, 0) == WAIT_TIMEOUT) {
        if (!TerminateProcess(child, 1) || WaitForSingleObject(child, 2000) != WAIT_OBJECT_0) {
            log_text(L"Could not stop the session. Try again.\r\n");
            return 0;
        }
        log_text(L"\r\nSession stopped.\r\n");
    }
    if (child) close_session();
    return 1;
}

static void layout(HWND w)
{
    RECT r;
    int width, height, half;
    GetClientRect(w, &r);
    width = r.right - 32; height = r.bottom;
    if (width < 250) width = 250;
    half = (width - 8) / 2;
    MoveWindow(task_box, 16, 44, width, 28, TRUE);
    MoveWindow(GetDlgItem(w, 110), 16, 80, width, 42, TRUE);
    MoveWindow(guide_button, 16, 128, half, 30, TRUE);
    MoveWindow(execute_button, 24 + half, 128, half, 30, TRUE);
    MoveWindow(voice_guide_button, 16, 166, half, 30, TRUE);
    MoveWindow(voice_execute_button, 24 + half, 166, half, 30, TRUE);
    MoveWindow(stop_button, 16, 204, 90, 28, TRUE);
    MoveWindow(status_label, 116, 210, width - 100, 22, TRUE);
    MoveWindow(log_box, 16, 244, width, height > 266 ? height - 260 : 40, TRUE);
}

static LRESULT CALLBACK panel_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        panel_window = w;
        CreateWindowExW(0, L"STATIC", L"Describe a task", WS_CHILD | WS_VISIBLE,
                         16, 16, 240, 20, w, NULL, NULL, NULL);
        task_box = control(w, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, ID_TASK);
        SendMessageW(task_box, EM_SETLIMITTEXT, 800, 0);
        control(w, L"STATIC", L"Other tasks share desktop screenshots and task text with OpenRouter. "
                L"Close private windows and focus your target within 5 seconds.", 0, 110);
        guide_button = control(w, L"BUTTON", L"Guide", WS_TABSTOP | BS_PUSHBUTTON, ID_GUIDE);
        execute_button = control(w, L"BUTTON", L"Execute", WS_TABSTOP | BS_PUSHBUTTON, ID_EXECUTE);
        voice_guide_button = control(w, L"BUTTON", L"Voice guide", WS_TABSTOP | BS_PUSHBUTTON, ID_VGUIDE);
        voice_execute_button = control(w, L"BUTTON", L"Voice execute", WS_TABSTOP | BS_PUSHBUTTON, ID_VEXECUTE);
        stop_button = control(w, L"BUTTON", L"Stop", WS_TABSTOP | BS_PUSHBUTTON, ID_STOP);
        status_label = control(w, L"STATIC", L"Ready", 0, ID_STATUS);
        log_box = control(w, L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, ID_LOG);
        running_state(0);
        SetTimer(w, TIMER_POLL, 100, NULL);
        SetFocus(task_box);
        return 0;
    case WM_SIZE:
        if (task_box) layout(w);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = 560;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = 380;
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED) break;
        switch (LOWORD(wp)) {
        case ID_GUIDE: start_session(L"--panel-guide", 1); return 0;
        case ID_EXECUTE: start_session(L"--panel-execute", 1); return 0;
        case ID_VGUIDE: start_session(L"--voice-guide", 0); return 0;
        case ID_VEXECUTE: start_session(L"--voice-execute", 0); return 0;
        case ID_STOP: (void)stop_session(); return 0;
        }
        break;
    case WM_TIMER:
        if (wp == TIMER_POLL) poll_session();
        return 0;
    case WM_CLOSE:
        if (!stop_session()) return 0;
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        KillTimer(w, TIMER_POLL);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int icarus_panel_run(void)
{
    static const wchar_t cls[] = L"IcarusDesktopPanel";
    WNDCLASSW wc;
    HWND w;
    MSG msg;
    int result;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = cls;
    if (!RegisterClassW(&wc)) return 1;
    w = CreateWindowExW(0, cls, L"Icarus Desktop Agent", WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, CW_USEDEFAULT, 580, 440, NULL, NULL, wc.hInstance, NULL);
    if (!w) return 1;
    ShowWindow(w, SW_SHOW);
    UpdateWindow(w);
    while ((result = GetMessageW(&msg, NULL, 0, 0)) > 0) {
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return result < 0 ? 1 : (int)msg.wParam;
}
