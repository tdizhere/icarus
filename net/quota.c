#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>
#include "quota.h"

#define VQ_MAGIC UINT64_C(0x4943415255535131)
typedef struct { uint64_t magic, day, last, count, check; } vq_disk_t;

static uint64_t checksum(const vq_disk_t *d)
{
    return VQ_MAGIC ^ d->day ^ d->last ^ d->count ^ UINT64_C(0x9e3779b97f4a7c15);
}

int vq_reserve_at(vq_state_t *state, uint64_t now)
{
    uint64_t day = now / 86400u;
    if (!state || !now || state->count > VQ_DAILY_MAX || now < state->last ||
        (state->last && now - state->last < VQ_INTERVAL_SECONDS) ||
        (state->day == day && state->count >= VQ_DAILY_MAX) ||
        (state->last && state->day != state->last / 86400u)) return 0;
    if (state->day != day) state->count = 0;
    state->day = day;
    state->last = now;
    ++state->count;
    return 1;
}

static int update_budget(int block)
{
    HANDLE file;
    FILETIME ft;
    ULARGE_INTEGER ticks;
    LARGE_INTEGER size, zero;
    DWORD n;
    wchar_t path[1024], *slash;
    unsigned attempts = 0;
    vq_disk_t disk = {0};
    vq_state_t state = {0};
    int ok = 0;
    /* Exclusive open serializes reservations across processes. Corruption denies. */
    n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (!n || n >= sizeof(path) / sizeof(path[0]) || !(slash = wcsrchr(path, L'\\')) ||
        (size_t)(slash - path) + 1u + 24u >= sizeof(path) / sizeof(path[0])) return 0;
    wcscpy(slash + 1, L"memory\\vision-quota.dat");
    do {
        file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                           0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE || !block || GetLastError() != ERROR_SHARING_VIOLATION) break;
        Sleep(50);
    } while (++attempts < 40u);
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileSizeEx(file, &size)) goto done;
    if (size.QuadPart) {
        if (size.QuadPart != sizeof(disk) || !ReadFile(file, &disk, sizeof(disk), &n, NULL) ||
            n != sizeof(disk) || disk.magic != VQ_MAGIC || disk.check != checksum(&disk) ||
            disk.count == 0 || disk.count > VQ_DAILY_MAX || disk.day != disk.last / 86400u) goto done;
        state.day = disk.day; state.last = disk.last; state.count = disk.count;
    }
    GetSystemTimeAsFileTime(&ft);
    ticks.LowPart = ft.dwLowDateTime; ticks.HighPart = ft.dwHighDateTime;
    if (block) {
        uint64_t now = ticks.QuadPart / UINT64_C(10000000);
        if (!now || now < state.last) goto done;
        state.day = now / 86400u;
        state.last = now;
        state.count = VQ_DAILY_MAX;
    } else if (!vq_reserve_at(&state, ticks.QuadPart / UINT64_C(10000000))) goto done;
    disk.magic = VQ_MAGIC; disk.day = state.day; disk.last = state.last; disk.count = state.count;
    disk.check = checksum(&disk);
    zero.QuadPart = 0;
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN) ||
        !WriteFile(file, &disk, sizeof(disk), &n, NULL) || n != sizeof(disk) ||
        !FlushFileBuffers(file)) goto done;
    ok = 1;
done:
    CloseHandle(file);
    return ok;
}

int vq_reserve(void) { return update_budget(0); }
int vq_block_day(void) { return update_budget(1); }
