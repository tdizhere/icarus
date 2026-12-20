#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <sapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "voice.h"
#include "session.h"
#include "credential.h"
#include "safety_gate.h"
#include "launcher.h"

/* Dictation is local to the installed desktop SAPI engine. Audio is never saved. */
static HRESULT default_audio(ISpRecognizer *rec)
{
    ISpObjectTokenCategory *cat = NULL;
    ISpObjectToken *token = NULL;
    wchar_t *id = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_SpObjectTokenCategory, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_ISpObjectTokenCategory, (void **)&cat);
    if (SUCCEEDED(hr)) hr = ISpObjectTokenCategory_SetId(cat, SPCAT_AUDIOIN, FALSE);
    if (SUCCEEDED(hr)) hr = ISpObjectTokenCategory_GetDefaultTokenId(cat, &id);
    if (SUCCEEDED(hr)) hr = CoCreateInstance(&CLSID_SpObjectToken, NULL, CLSCTX_INPROC_SERVER,
                                              &IID_ISpObjectToken, (void **)&token);
    if (SUCCEEDED(hr)) hr = ISpObjectToken_SetId(token, NULL, id, FALSE);
    if (SUCCEEDED(hr)) hr = ISpRecognizer_SetInput(rec, (IUnknown *)token, TRUE);
    if (id) CoTaskMemFree(id);
    if (token) ISpObjectToken_Release(token);
    if (cat) ISpObjectTokenCategory_Release(cat);
    return hr;
}

static int append_result(ISpRecoResult *result, wchar_t *out, size_t cap)
{
    SPPHRASE *phrase = NULL;
    wchar_t *text = NULL;
    size_t used = wcslen(out), n;
    int ok = 0;
    if (FAILED(ISpRecoResult_GetPhrase(result, &phrase)) || !phrase || phrase->Rule.Confidence < 0)
        goto done;
    if (FAILED(ISpRecoResult_GetText(result, SP_GETWHOLEPHRASE, SP_GETWHOLEPHRASE,
                                    TRUE, &text, NULL)) || !text) goto done;
    n = wcslen(text);
    if (!n || n + used + (used ? 1u : 0u) >= cap) goto done;
    if (used) out[used++] = L' ';
    memcpy(out + used, text, (n + 1u) * sizeof(*out));
    ok = 1;
done:
    if (text) CoTaskMemFree(text);
    if (phrase) CoTaskMemFree(phrase);
    return ok;
}

static int dictate(const wchar_t *wav, wchar_t *out, size_t cap)
{
    ISpRecognizer *rec = NULL;
    ISpRecoContext *ctx = NULL;
    ISpRecoGrammar *grammar = NULL;
    ISpStream *stream = NULL;
    HANDLE event;
    ULONGLONG start, last = 0;
    HRESULT hr;
    int ok = 0, overflow = 0, ended = 0;
    out[0] = 0;
    hr = CoCreateInstance(&CLSID_SpInprocRecognizer, NULL, CLSCTX_INPROC_SERVER,
                          &IID_ISpRecognizer, (void **)&rec);
    if (SUCCEEDED(hr) && wav) {
        hr = CoCreateInstance(&CLSID_SpStream, NULL, CLSCTX_INPROC_SERVER, &IID_ISpStream, (void **)&stream);
        if (SUCCEEDED(hr)) hr = ISpStream_BindToFile(stream, wav, SPFM_OPEN_READONLY, NULL, NULL, 0);
        if (SUCCEEDED(hr)) hr = ISpRecognizer_SetInput(rec, (IUnknown *)stream, TRUE);
    } else if (SUCCEEDED(hr)) hr = default_audio(rec);
    if (SUCCEEDED(hr)) hr = ISpRecognizer_CreateRecoContext(rec, &ctx);
    if (SUCCEEDED(hr)) hr = ISpRecoContext_SetNotifyWin32Event(ctx);
    if (SUCCEEDED(hr)) hr = ISpRecoContext_SetInterest(ctx,
        SPFEI(SPEI_RECOGNITION) | SPFEI(SPEI_END_SR_STREAM),
        SPFEI(SPEI_RECOGNITION) | SPFEI(SPEI_END_SR_STREAM));
    if (SUCCEEDED(hr)) hr = ISpRecoContext_CreateGrammar(ctx, 1, &grammar);
    if (SUCCEEDED(hr)) hr = ISpRecoGrammar_LoadDictation(grammar, NULL, SPLO_STATIC);
    if (FAILED(hr)) goto done;
    event = ISpRecoContext_GetNotifyEventHandle(ctx);
    if (!event || event == INVALID_HANDLE_VALUE) goto done;
    hr = ISpRecoGrammar_SetDictationState(grammar, SPRS_ACTIVE);
    if (FAILED(hr)) goto done;
    if (!wav) { puts("Listening locally for your task (up to 25 seconds). Escape cancels."); fflush(stdout); }
    start = GetTickCount64();
    while (GetTickCount64() - start < 25000u && !ended) {
        SPEVENT ev;
        ULONG fetched = 0;
        if (!wav && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) { overflow = 1; break; }
        if (WaitForSingleObject(event, 100) == WAIT_FAILED) break;
        while (SUCCEEDED(ISpRecoContext_GetEvents(ctx, 1, &ev, &fetched)) && fetched) {
            if (ev.eEventId == SPEI_RECOGNITION && ev.elParamType == SPET_LPARAM_IS_OBJECT) {
                if (append_result((ISpRecoResult *)ev.lParam, out, cap)) last = GetTickCount64();
                else if (wcslen(out) + 32u >= cap) overflow = 1;
            }
            if (ev.eEventId == SPEI_END_SR_STREAM) ended = 1;
            if ((ev.elParamType == SPET_LPARAM_IS_OBJECT || ev.elParamType == SPET_LPARAM_IS_TOKEN) && ev.lParam)
                IUnknown_Release((IUnknown *)ev.lParam);
            fetched = 0;
        }
        if (!wav && last && GetTickCount64() - last > 2500u) break;
    }
    ok = out[0] && !overflow;
done:
    if (grammar) { (void)ISpRecoGrammar_SetDictationState(grammar, SPRS_INACTIVE); ISpRecoGrammar_Release(grammar); }
    if (ctx) ISpRecoContext_Release(ctx);
    if (rec) ISpRecognizer_Release(rec);
    if (stream) ISpStream_Release(stream);
    if (FAILED(hr)) fprintf(stderr, "Windows speech initialization failed (0x%08lx).\n", (unsigned long)hr);
    return ok;
}

int icarus_voice_run(int execute, const wchar_t *wav_path, int preview_only)
{
    wchar_t words[900] = {0};
    char task[901] = {0};
    char answer[16];
    HRESULT hr;
    int rc = 1, n;
    void *job;
    if (!preview_only) {
        char key[512];
        int available = ic_credential_load(key, sizeof(key));
        SecureZeroMemory(key, sizeof(key));
        if (!available) { puts("OpenRouter key missing or invalid. Run --key-setup."); return 1; }
    }
    job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    if (!job || !sg_assign_self_to_job(job)) { puts("Could not apply the agent memory limit."); return 1; }
    if (!wav_path) {
        printf("Open the default microphone for local dictation? Type YES: "); fflush(stdout);
        if (!fgets(answer, sizeof(answer), stdin) || strcmp(answer, "YES\n") != 0) return 2;
    }
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) return 1;
    if (!dictate(wav_path, words, sizeof(words) / sizeof(words[0]))) {
        puts("No usable speech recognized. No action taken."); goto done;
    }
    n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, words, -1, task, sizeof(task), NULL, NULL);
    if (n <= 1 || n > 801) { puts("Task is too long or invalid."); goto done; }
    if (preview_only) { wprintf(L"Recognized task: %ls\n", words); rc = 0; goto done; }
    wprintf(L"Recognized task: %ls\n", words);
    printf("Use this task? Type YES: "); fflush(stdout);
    if (!fgets(answer, sizeof(answer), stdin) || strcmp(answer, "YES\n") != 0) { rc = 2; goto done; }
    CoUninitialize();
    rc = icarus_session_run(task, execute);
    SecureZeroMemory(task, sizeof(task)); SecureZeroMemory(words, sizeof(words));
    return rc;
done:
    SecureZeroMemory(task, sizeof(task)); SecureZeroMemory(words, sizeof(words));
    CoUninitialize();
    return rc;
}
