#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>
#include <stdio.h>
#include <string.h>
#include "credential.h"

static const wchar_t target[] = L"Icarus/OpenRouter";

static int valid(const char *key, size_t len)
{
    size_t i;
    if (len < 12 || len >= 512 || memcmp(key, "sk-or-v1-", 9)) return 0;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
    }
    return 1;
}

int ic_credential_load(char *key, size_t cap)
{
    PCREDENTIALW cred = NULL;
    DWORD n;
    int ok = 0;
    if (!key || cap < 2 || cap > 512) return 0;
    SecureZeroMemory(key, cap);
    SetLastError(ERROR_SUCCESS);
    n = GetEnvironmentVariableA("OPENROUTER_API_KEY", key, (DWORD)cap);
    if (n || GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        if (n < cap && valid(key, n)) return 1;
        SecureZeroMemory(key, cap); return 0;
    }
    if (CredReadW(target, CRED_TYPE_GENERIC, 0, &cred)) {
        n = cred->CredentialBlobSize;
        if (cred->CredentialBlob && n < cap && valid((const char *)cred->CredentialBlob, n)) {
            memcpy(key, cred->CredentialBlob, n); key[n] = 0; ok = 1;
        }
        if (cred->CredentialBlob && n) SecureZeroMemory(cred->CredentialBlob, n);
        CredFree(cred);
    }
    if (!ok) SecureZeroMemory(key, cap);
    return ok;
}

int ic_credential_setup(void)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode, n = 0;
    char key[512] = {0};
    CREDENTIALW cred = {0};
    int ok = 0;
    if (!GetConsoleMode(input, &mode)) { puts("Key setup requires an interactive console."); return 1; }
    puts("Store the OpenRouter key in Windows Credential Manager for this user.");
    printf("OpenRouter key (hidden): "); fflush(stdout);
    if (!SetConsoleMode(input, mode & ~ENABLE_ECHO_INPUT)) return 1;
    if (!ReadConsoleA(input, key, sizeof(key) - 1, &n, NULL)) n = 0;
    (void)SetConsoleMode(input, mode);
    puts("");
    if (!n || (key[n-1] != '\n' && key[n-1] != '\r')) {
        puts("Key input was incomplete or too long."); goto done;
    }
    while (n && (key[n-1] == '\r' || key[n-1] == '\n')) key[--n] = 0;
    if (!valid(key, n)) { puts("Invalid OpenRouter key format."); goto done; }
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = (LPWSTR)target;
    cred.CredentialBlob = (LPBYTE)key;
    cred.CredentialBlobSize = n;
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.UserName = L"Icarus";
    ok = CredWriteW(&cred, 0) != 0;
    puts(ok ? "Key stored in Windows Credential Manager." : "Credential storage failed.");
done:
    SecureZeroMemory(key, sizeof(key));
    return ok ? 0 : 1;
}
