#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "session_backend.h"
#include "vision.h"
#include "png.h"
#include "quota.h"
#include "credential.h"

/* One session worker at a time. No captured data is written to disk. */
static uint8_t png_bytes[VIS_PNG_MAX];
static char request_body[VIS_BODY_MAX];
static char response_body[VIS_RESPONSE_MAX];

int session_plan(const char *task, const uint8_t *bgra, unsigned width,
                 unsigned height, session_action_t *out)
{
    char key[VIS_KEY_MAX];
    char model[VIS_MODEL_MAX];
    vis_config_t cfg;
    vis_image_t image = {0};
    vis_result_t result = {0};
    size_t png_len = 0;
    DWORD n;
    int status, ok = 0;
    if (!task || !bgra || !out || width > 3840u || height > 2160u) return 0;
    memset(out, 0, sizeof(*out));
    if (!ic_credential_load(key, sizeof(key))) {
        fprintf(stderr, "OpenRouter key missing or invalid. Run --key-setup.\n");
        SecureZeroMemory(key, sizeof(key)); return 0;
    }
    n = GetEnvironmentVariableA("ICARUS_VISION_MODEL", model, sizeof(model));
    if (!n) strcpy(model, "openrouter/free");
    if (n >= sizeof(model) || !vis_model_allowed(model)) {
        fprintf(stderr, "ICARUS_VISION_MODEL is not an allowed free model.\n");
        SecureZeroMemory(key, sizeof(key)); return 0;
    }
    status = png_encode_bgra(bgra, width, height, width * 4u, png_bytes,
                             sizeof(png_bytes), &png_len);
    if (status != PNG_OK) { fprintf(stderr, "PNG encoding failed (%d).\n", status); goto done; }
    vis_config_init(&cfg);
    cfg.api_key = key;
    cfg.model = model;
    cfg.receive_timeout_ms = 45000u;
    image.png = png_bytes;
    image.png_len = png_len;
    if (!vq_reserve()) {
        fprintf(stderr, "Local request budget or cooldown blocked this request. No request sent; the API key was not checked.\n");
        goto done;
    }
    out->reserved_tick_ms = GetTickCount64();
    status = vis_plan_request(&cfg, task, &image, request_body, sizeof(request_body),
                              response_body, sizeof(response_body), &result);
    if (status != VIS_OK) {
        if (result.http_status == 429u) {
            unsigned delay = result.retry_after_seconds > 60u ? result.retry_after_seconds : 60u;
            const char *source = result.limit_source == VIS_LIMIT_FREE_DAY ? "free daily limit" :
                result.limit_source == VIS_LIMIT_FREE_MINUTE ? "free minute limit" :
                result.limit_source == VIS_LIMIT_UPSTREAM ? "upstream provider capacity" : "source unspecified";
            int saved = result.limit_source == VIS_LIMIT_FREE_DAY ? vq_block_day() : vq_backoff(delay);
            fprintf(stderr, "OpenRouter HTTP 429 (%s). %s\n", source,
                saved ? (result.limit_source == VIS_LIMIT_FREE_DAY ? "Paused until the next UTC day." :
                         "Cooldown saved; no automatic retry.") : "Could not persist cooldown.");
        }
        fprintf(stderr, "Vision request failed (%s, HTTP %lu).\n", vis_status_name(status),
                (unsigned long)result.http_status);
        goto done;
    }
    out->risk = result.plan.risk == VIS_RISK_LOW ? RP_RISK_LOW :
                result.plan.risk == VIS_RISK_HIGH ? RP_RISK_HIGH : RP_RISK_UNKNOWN;
    switch (result.plan.action) {
    case VIS_ACTION_CLICK:
        out->kind = SESSION_CLICK;
        if (result.plan.coord == VIS_COORD_NORM) {
            if (result.plan.nx < 0 || result.plan.nx >= 1 || result.plan.ny < 0 || result.plan.ny >= 1) goto done;
            out->x = (unsigned)(result.plan.nx * width);
            out->y = (unsigned)(result.plan.ny * height);
        } else {
            if (result.plan.px < 0 || result.plan.py < 0) goto done;
            out->x = (unsigned)result.plan.px; out->y = (unsigned)result.plan.py;
        }
        ok = out->x < width && out->y < height;
        break;
    case VIS_ACTION_TYPE:
        out->kind = SESSION_TYPE;
        ok = result.plan.text_len > 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            result.plan.text, (int)result.plan.text_len, out->text, 255) > 0;
        break;
    case VIS_ACTION_PRESS:
        out->kind = SESSION_KEY;
        if (_stricmp(result.plan.keys, "enter") == 0) out->vk = VK_RETURN;
        else if (_stricmp(result.plan.keys, "tab") == 0) out->vk = VK_TAB;
        else if (_stricmp(result.plan.keys, "escape") == 0) out->vk = VK_ESCAPE;
        else goto done;
        ok = 1; break;
    case VIS_ACTION_DONE: out->kind = SESSION_DONE; ok = 1; break;
    case VIS_ACTION_GUIDE:
        out->kind = SESSION_GUIDE;
        ok = result.plan.text_len > 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            result.plan.text, (int)result.plan.text_len, out->text, 255) > 0;
        break;
    default: break;
    }
done:
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(request_body, sizeof(request_body));
    SecureZeroMemory(response_body, sizeof(response_body));
    SecureZeroMemory(png_bytes, sizeof(png_bytes));
    return ok;
}
