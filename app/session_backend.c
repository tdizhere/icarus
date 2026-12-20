#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "session_backend.h"
#include "vision.h"
#include "png.h"

/* One session worker at a time. No captured data is written to disk. */
static uint8_t png_bytes[VIS_PNG_MAX];
static char request_body[VIS_BODY_MAX];
static char response_body[VIS_RESPONSE_MAX];

int session_plan(const char *task, const uint8_t *bgra, unsigned width,
                 unsigned height, session_action_t *out)
{
    char key[VIS_KEY_MAX];
    vis_config_t cfg;
    vis_image_t image = {0};
    vis_result_t result;
    size_t png_len = 0;
    DWORD n;
    int status, ok = 0;
    if (!task || !bgra || !out || width > 3840u || height > 2160u) return 0;
    memset(out, 0, sizeof(*out));
    n = GetEnvironmentVariableA("OPENROUTER_API_KEY", key, sizeof(key));
    if (!n || n >= sizeof(key)) {
        fprintf(stderr, "OPENROUTER_API_KEY is missing or invalid.\n");
        SecureZeroMemory(key, sizeof(key)); return 0;
    }
    status = png_encode_bgra(bgra, width, height, width * 4u, png_bytes,
                             sizeof(png_bytes), &png_len);
    if (status != PNG_OK) { fprintf(stderr, "PNG encoding failed (%d).\n", status); goto done; }
    vis_config_init(&cfg);
    cfg.api_key = key;
    cfg.model = "nvidia/nemotron-3.5-super-vl:free";
    cfg.receive_timeout_ms = 30000u;
    image.png = png_bytes;
    image.png_len = png_len;
    status = vis_plan_request(&cfg, task, &image, request_body, sizeof(request_body),
                              response_body, sizeof(response_body), &result);
    if (status != VIS_OK) {
        fprintf(stderr, "Vision request failed (%s, HTTP %lu).\n", vis_status_name(status),
                (unsigned long)result.http_status);
        goto done;
    }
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
