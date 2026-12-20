#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <appmodel.h>
#include <ctype.h>
#include <string.h>
#include <wchar.h>
#include "local_launch.h"
#include "launcher.h"

typedef enum { APP_NONE, APP_CHROME, APP_EDGE, APP_SPOTIFY, APP_CALCULATOR,
               APP_NOTEPAD, APP_PAINT } app_id_t;

typedef struct {
    const char *name;
    const wchar_t *relative_exe;
    const wchar_t *family;
    const wchar_t *aumid;
} app_spec_t;

static const app_spec_t apps[] = {
    { "", NULL, NULL, NULL },
    { "chrome", L"\\Google\\Chrome\\Application\\chrome.exe", NULL, NULL },
    { "edge", L"\\Microsoft\\Edge\\Application\\msedge.exe", NULL, NULL },
    { "spotify", L"\\Spotify\\Spotify.exe", L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0",
      L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify" },
    { "calculator", NULL, L"Microsoft.WindowsCalculator_8wekyb3d8bbwe",
      L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App" },
    { "notepad", NULL, L"Microsoft.WindowsNotepad_8wekyb3d8bbwe",
      L"Microsoft.WindowsNotepad_8wekyb3d8bbwe!App" },
    { "paint", NULL, L"Microsoft.Paint_8wekyb3d8bbwe",
      L"Microsoft.Paint_8wekyb3d8bbwe!App" }
};

/* Only complete requests from the user are eligible. Arguments, paths,
 * punctuation in the middle, and chained tasks remain in the GUI planner. */
static app_id_t parse_app(const char *task)
{
    char normalized[96], *name;
    size_t n = 0, i;
    int space = 0;
    if (!task) return APP_NONE;
    while (*task && isspace((unsigned char)*task)) ++task;
    for (; *task; ++task) {
        unsigned char c = (unsigned char)*task;
        if (isspace(c)) { space = n != 0; continue; }
        if (c == '.' || c == '!' || c == '?') {
            const char *rest = task + 1;
            while (*rest && isspace((unsigned char)*rest)) ++rest;
            if (*rest) return APP_NONE;
            break;
        }
        if (!isalpha(c) || n + (space ? 1u : 0u) + 1u >= sizeof(normalized)) return APP_NONE;
        if (space) normalized[n++] = ' ';
        space = 0;
        normalized[n++] = (char)tolower(c);
    }
    normalized[n] = 0;
    name = normalized;
    if (!strncmp(name, "please ", 7)) name += 7;
    if (!strncmp(name, "open ", 5)) name += 5;
    else if (!strncmp(name, "launch ", 7)) name += 7;
    else if (!strncmp(name, "start ", 6)) name += 6;
    else return APP_NONE;
    if (!strncmp(name, "the ", 4)) name += 4;
    n = strlen(name);
    if (n >= 12 && !strcmp(name + n - 12, " application")) name[n - 12] = 0;
    else if (n >= 4 && !strcmp(name + n - 4, " app")) name[n - 4] = 0;
    if (!strcmp(name, "google chrome") || !strcmp(name, "chrome browser")) return APP_CHROME;
    if (!strcmp(name, "microsoft edge") || !strcmp(name, "edge browser")) return APP_EDGE;
    for (i = 1; i < sizeof(apps) / sizeof(apps[0]); ++i)
        if (!strcmp(name, apps[i].name)) return (app_id_t)i;
    return APP_NONE;
}

int ll_is_spotify_request(const char *task) { return parse_app(task) == APP_SPOTIFY; }
int ll_is_app_request(const char *task) { return parse_app(task) != APP_NONE; }

/* Resolve only fixed locations below known Windows folders. Hold the image
 * open while launching and reject junctions, redirects and nonlocal paths. */
static HANDLE open_image(int folder, const wchar_t *relative, wchar_t *path, size_t cap)
{
    wchar_t final[SKYDIVE_MAX_PATH_WCHARS + 8];
    HANDLE file;
    DWORD n, attrs;
    if (!relative || cap < MAX_PATH ||
        FAILED(SHGetFolderPathW(NULL, folder | CSIDL_FLAG_DONT_VERIFY, NULL, SHGFP_TYPE_CURRENT, path)))
        return INVALID_HANDLE_VALUE;
    if (wcslen(path) + wcslen(relative) + 1u > cap) return INVALID_HANDLE_VALUE;
    wcscat(path, relative);
    if (!((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\') return INVALID_HANDLE_VALUE;
    attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return INVALID_HANDLE_VALUE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    n = GetFinalPathNameByHandleW(file, final, sizeof(final) / sizeof(final[0]), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= sizeof(final) / sizeof(final[0]) || wcsncmp(final, L"\\\\?\\", 4) ||
        _wcsicmp(final + 4, path)) {
        CloseHandle(file); return INVALID_HANDLE_VALUE;
    }
    return file;
}

/* Activate only a fixed registered package family and application ID. */
static int activate_package(const app_spec_t *app)
{
    PWSTR packages[16];
    wchar_t storage[4096];
    UINT32 count = 16, chars = sizeof(storage) / sizeof(storage[0]);
    IApplicationActivationManager *manager = NULL;
    HRESULT init, hr;
    LONG status;
    int result;
    if (!app->family || !app->aumid) return 0;
    status = GetPackagesByPackageFamily(app->family, &count, packages, &chars, storage);
    if (status != ERROR_SUCCESS) return -1;
    if (!count) return 0;
    init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return -1;
    hr = CoCreateInstance(&CLSID_ApplicationActivationManager, NULL, CLSCTX_LOCAL_SERVER,
                          &IID_IApplicationActivationManager, (void **)&manager);
    if (SUCCEEDED(hr)) {
        DWORD pid = 0;
        hr = IApplicationActivationManager_ActivateApplication(manager, app->aumid, NULL, AO_NONE, &pid);
    }
    result = SUCCEEDED(hr) ? 1 : -1;
    if (manager) IApplicationActivationManager_Release(manager);
    if (SUCCEEDED(init)) CoUninitialize();
    return result;
}

typedef struct {
    const wchar_t *path;
    HWND window;
    DWORD pid;
} window_search_t;

static BOOL CALLBACK find_app_window(HWND window, LPARAM data)
{
    window_search_t *search = (window_search_t *)data;
    wchar_t image[SKYDIVE_MAX_PATH_WCHARS];
    DWORD pid = 0, chars = SKYDIVE_MAX_PATH_WCHARS;
    HANDLE process;
    int match;
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) ||
        !GetWindowThreadProcessId(window, &pid) || !pid) return TRUE;
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return TRUE;
    match = QueryFullProcessImageNameW(process, 0, image, &chars) &&
            !_wcsicmp(image, search->path);
    CloseHandle(process);
    if (!match) return TRUE;
    search->window = window;
    search->pid = pid;
    return FALSE;
}

/* Focus only a window whose process image matches the validated executable.
 * Windows may deny foreground activation; in that case launch normally. */
static int focus_existing(const wchar_t *path)
{
    window_search_t search = {path, NULL, 0};
    DWORD current_pid = 0;
    EnumWindows(find_app_window, (LPARAM)&search);
    if (!search.window || !GetWindowThreadProcessId(search.window, &current_pid) ||
        current_pid != search.pid) return 0;
    if (IsIconic(search.window)) ShowWindowAsync(search.window, SW_RESTORE);
    return GetForegroundWindow() == search.window || SetForegroundWindow(search.window);
}

ll_status_t ll_open_requested_app(const char *task, const sg_control_state_t *control, int64_t now_qpc)
{
    static const int folders[] = { CSIDL_PROGRAM_FILES, CSIDL_PROGRAM_FILESX86,
                                   CSIDL_LOCAL_APPDATA, CSIDL_APPDATA };
    app_id_t id = parse_app(task);
    const app_spec_t *app;
    wchar_t path[SKYDIVE_MAX_PATH_WCHARS];
    sg_request_t req = {0};
    sg_decision_t decision;
    size_t i;
    int rc;
    if (id == APP_NONE) return LL_NOT_HANDLED;
    if (!control) return LL_FAILED;
    app = &apps[id];
    req.intent_id = 1;
    req.issued_epoch = control->epoch;
    req.issued_qpc = now_qpc;
    req.max_age_ms = 2000;
    req.action = SG_ACT_GUI_INPUT;
    req.declared_scope = SG_SCOPE_APP;
    if (sg_evaluate(control, &req, now_qpc).verdict != SG_ALLOW) return LL_FAILED;
    if (app->relative_exe) {
        for (i = 0; i < sizeof(folders) / sizeof(folders[0]); ++i) {
            HANDLE file = open_image(folders[i], app->relative_exe, path, SKYDIVE_MAX_PATH_WCHARS);
            if (file == INVALID_HANDLE_VALUE) continue;
            if (focus_existing(path)) { CloseHandle(file); return LL_OPENED; }
            rc = sg_launch_detached(control, &req, now_qpc, path, NULL, false, &decision, NULL);
            CloseHandle(file);
            return rc == SG_LAUNCH_OK ? LL_OPENED : LL_FAILED;
        }
    }
    rc = activate_package(app);
    return rc > 0 ? LL_OPENED : rc == 0 ? LL_NOT_INSTALLED : LL_FAILED;
}
