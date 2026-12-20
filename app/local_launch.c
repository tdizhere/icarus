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

/* Parse only a direct, standalone request. No arguments or shell syntax. */
int ll_is_spotify_request(const char *task)
{
    char normalized[80];
    size_t n = 0;
    int space = 0;
    if (!task) return 0;
    while (*task && isspace((unsigned char)*task)) ++task;
    for (; *task; ++task) {
        unsigned char c = (unsigned char)*task;
        if (isspace(c)) { space = n != 0; continue; }
        if (c == '.' || c == '!' || c == '?') {
            const char *rest = task + 1;
            while (*rest && isspace((unsigned char)*rest)) ++rest;
            if (*rest) return 0;
            break;
        }
        if (!isalpha(c) || n + (space ? 1u : 0u) + 1u >= sizeof(normalized)) return 0;
        if (space) normalized[n++] = ' ';
        space = 0;
        normalized[n++] = (char)tolower(c);
    }
    normalized[n] = 0;
    return !strcmp(normalized, "open spotify") || !strcmp(normalized, "open the spotify") ||
           !strcmp(normalized, "open spotify app") || !strcmp(normalized, "open spotify application") ||
           !strcmp(normalized, "open the spotify app") || !strcmp(normalized, "open the spotify application") ||
           !strcmp(normalized, "please open spotify") || !strcmp(normalized, "launch spotify") ||
           !strcmp(normalized, "start spotify");
}

/* Hold the file open without write/delete sharing while validating and launching. */
static HANDLE open_spotify_image(int folder, wchar_t *path, size_t cap)
{
    wchar_t final[SKYDIVE_MAX_PATH_WCHARS + 8];
    HANDLE file;
    DWORD n, attrs;
    if (cap < MAX_PATH || FAILED(SHGetFolderPathW(NULL, folder | CSIDL_FLAG_DONT_VERIFY,
                                                 NULL, SHGFP_TYPE_CURRENT, path))) return INVALID_HANDLE_VALUE;
    if (wcslen(path) + wcslen(L"\\Spotify\\Spotify.exe") + 1u > cap) return INVALID_HANDLE_VALUE;
    wcscat(path, L"\\Spotify\\Spotify.exe");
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

/* Check the installed package family before asking the activation broker.
 * Never accept an application ID or activation arguments from the model. */
static int spotify_store_activate(void)
{
    static const wchar_t appid[] = L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify";
    static const wchar_t family[] = L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0";
    PWSTR packages[16];
    wchar_t storage[4096];
    UINT32 count = 16, chars = sizeof(storage) / sizeof(storage[0]);
    IApplicationActivationManager *manager = NULL;
    HRESULT init, hr;
    LONG status = GetPackagesByPackageFamily(family, &count, packages, &chars, storage);
    int result = 0;
    if (status == ERROR_INSUFFICIENT_BUFFER) return -1;
    if (status != ERROR_SUCCESS) return -1;
    if (!count) return 0;
    init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return -1;
    hr = CoCreateInstance(&CLSID_ApplicationActivationManager, NULL, CLSCTX_LOCAL_SERVER,
                          &IID_IApplicationActivationManager, (void **)&manager);
    if (SUCCEEDED(hr)) {
        DWORD pid = 0;
        hr = IApplicationActivationManager_ActivateApplication(manager, appid, NULL, AO_NONE, &pid);
    }
    result = SUCCEEDED(hr) ? 1 : -1;
    if (manager) IApplicationActivationManager_Release(manager);
    if (SUCCEEDED(init)) CoUninitialize();
    return result;
}

ll_status_t ll_open_requested_app(const char *task, const sg_control_state_t *control, int64_t now_qpc)
{
    wchar_t path[SKYDIVE_MAX_PATH_WCHARS];
    HANDLE file = INVALID_HANDLE_VALUE;
    sg_request_t req = {0};
    sg_decision_t decision;
    int rc;
    if (!ll_is_spotify_request(task)) return LL_NOT_HANDLED;
    if (!control) return LL_FAILED;
    file = open_spotify_image(CSIDL_APPDATA, path, SKYDIVE_MAX_PATH_WCHARS);
    if (file == INVALID_HANDLE_VALUE) file = open_spotify_image(CSIDL_LOCAL_APPDATA, path, SKYDIVE_MAX_PATH_WCHARS);
    req.intent_id = 1;
    req.issued_epoch = control->epoch;
    req.issued_qpc = now_qpc;
    req.max_age_ms = 2000;
    req.action = SG_ACT_GUI_INPUT;
    req.declared_scope = SG_SCOPE_APP;
    if (file == INVALID_HANDLE_VALUE) {
        int activated;
        if (sg_evaluate(control, &req, now_qpc).verdict != SG_ALLOW) return LL_FAILED;
        activated = spotify_store_activate();
        return activated > 0 ? LL_OPENED : activated == 0 ? LL_NOT_INSTALLED : LL_FAILED;
    }
    rc = sg_launch_detached(control, &req, now_qpc, path, NULL, false, &decision, NULL);
    CloseHandle(file);
    return rc == SG_LAUNCH_OK ? LL_OPENED : LL_FAILED;
}
