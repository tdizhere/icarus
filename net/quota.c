#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>
#include "quota.h"

#define VQ_MAGIC_V1 UINT64_C(0x4943415255535131)
#define VQ_MAGIC_V2 UINT64_C(0x4943415255535132)
#define VQ_CHECK UINT64_C(0x9e3779b97f4a7c15)
typedef struct { uint64_t magic, day, last, count, check; } vq_disk_v1_t;
typedef struct { uint64_t magic, day, last, count, blocked_until, check; } vq_disk_t;

static uint64_t checksum(const vq_disk_t *d)
{
    return d->magic ^ d->day ^ d->last ^ d->count ^ d->blocked_until ^ VQ_CHECK;
}

int vq_reserve_at(vq_state_t *state, uint64_t now)
{
    uint64_t day = now / 86400u;
    if (!state || !now || state->count > VQ_DAILY_MAX || now < state->last ||
        now < state->blocked_until ||
        (state->last && now - state->last < VQ_INTERVAL_SECONDS) ||
        (state->day == day && state->count >= VQ_DAILY_MAX) ||
        (state->last && state->day != state->last / 86400u)) return 0;
    if (state->day != day) state->count = 0;
    state->day = day;
    state->last = now;
    state->blocked_until = 0;
    ++state->count;
    return 1;
}

enum { VQ_RESERVE, VQ_PAUSE_DAY, VQ_BACKOFF, VQ_RECOVER };

static int update_budget(int action, unsigned seconds)
{
    HANDLE file;
    FILETIME ft;
    ULARGE_INTEGER ticks;
    LARGE_INTEGER size, zero;
    DWORD n;
    wchar_t path[1024], *slash;
    unsigned attempts = 0;
    vq_disk_t disk = {0};
    vq_disk_v1_t old = {0};
    vq_state_t state = {0};
    uint64_t now;
    int legacy = 0, ok = 0;
    n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (!n || n >= sizeof(path) / sizeof(path[0]) || !(slash = wcsrchr(path, L'\\')) ||
        (size_t)(slash - path) + 1u + 24u >= sizeof(path) / sizeof(path[0])) return 0;
    wcscpy(slash + 1, L"memory\\vision-quota.dat");
    do {
        file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE || action == VQ_RESERVE || GetLastError() != ERROR_SHARING_VIOLATION) break;
        Sleep(50);
    } while (++attempts < 40u);
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileSizeEx(file, &size)) goto done;
    if (size.QuadPart == sizeof(old)) {
        if (!ReadFile(file, &old, sizeof(old), &n, NULL) || n != sizeof(old) ||
            old.magic != VQ_MAGIC_V1 || old.check != (VQ_MAGIC_V1 ^ old.day ^ old.last ^ old.count ^ VQ_CHECK) ||
            !old.count || old.count > VQ_DAILY_MAX || old.day != old.last / 86400u) goto done;
        state.day = old.day; state.last = old.last; state.count = old.count;
        legacy = 1;
    } else if (size.QuadPart == sizeof(disk)) {
        if (!ReadFile(file, &disk, sizeof(disk), &n, NULL) || n != sizeof(disk) ||
            disk.magic != VQ_MAGIC_V2 || disk.check != checksum(&disk) || disk.count > VQ_DAILY_MAX ||
            !disk.last || disk.day != disk.last / 86400u) goto done;
        state.day = disk.day; state.last = disk.last; state.count = disk.count;
        state.blocked_until = disk.blocked_until;
    } else if (size.QuadPart != 0) goto done;
    GetSystemTimeAsFileTime(&ft);
    ticks.LowPart = ft.dwLowDateTime; ticks.HighPart = ft.dwHighDateTime;
    now = ticks.QuadPart / UINT64_C(10000000);
    if (!now || now < state.last) goto done;
    if (action == VQ_RESERVE) {
        if (!vq_reserve_at(&state, now)) goto done;
    } else if (action == VQ_RECOVER) {
        /* Old manual pauses used the same saturated counter as the old cap.
         * Only that legacy format can be recovered, once, after a full minute. */
        if (!legacy || state.count != VQ_DAILY_MAX || now - state.last < 60u) goto done;
        state.count = 0;
        state.last = now;
        state.day = now / 86400u;
        state.blocked_until = now + VQ_INTERVAL_SECONDS;
    } else {
        if (action == VQ_PAUSE_DAY) state.blocked_until = (now / 86400u + 1u) * 86400u;
        else {
            if (seconds < 60u) seconds = 60u;
            if (seconds > 86400u) seconds = 86400u;
            if (state.blocked_until < now + seconds) state.blocked_until = now + seconds;
        }
        /* Keep last/count coherent even when pausing an empty or previous-day file. */
        if (state.day != now / 86400u) state.count = 0;
        state.day = now / 86400u;
        state.last = now;
    }
    disk.magic = VQ_MAGIC_V2; disk.day = state.day; disk.last = state.last;
    disk.count = state.count; disk.blocked_until = state.blocked_until; disk.check = checksum(&disk);
    zero.QuadPart = 0;
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN) ||
        !WriteFile(file, &disk, sizeof(disk), &n, NULL) || n != sizeof(disk) ||
        !SetEndOfFile(file) || !FlushFileBuffers(file)) goto done;
    ok = 1;
done:
    CloseHandle(file);
    return ok;
}

int vq_reserve(void) { return update_budget(VQ_RESERVE, 0); }
int vq_block_day(void) { return update_budget(VQ_PAUSE_DAY, 0); }
int vq_backoff(unsigned seconds) { return update_budget(VQ_BACKOFF, seconds); }
int vq_recover_legacy_pause(void) { return update_budget(VQ_RECOVER, 0); }
