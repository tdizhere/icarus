#ifndef SKYDIVE_HUD_H
#define SKYDIVE_HUD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* Layered click-through GDI GUIDE HUD (Ticket TKT-015)                      */
/* Pure C11 + Win32 GDI, zero heap, zero DB, 0 MB VRAM.                      */
/* ========================================================================= */

#define HUD_MAX_BOXES         16u
#define HUD_CALLOUT_CAP       96u   /* UTF-16 code units incl. NUL */
#define HUD_LIVE_DOT_RADIUS   5
#define HUD_LIVE_DOT_MARGIN   12
#define HUD_BOX_BORDER_PX     2
#define HUD_MAX_RAM_BYTES     (20ULL * 1024ULL * 1024ULL)

typedef enum {
    HUD_MODE_GUIDE   = 0,
    HUD_MODE_EXECUTE = 1,
    HUD_MODE_PAUSED  = 2
} hud_mode_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} hud_box_t;

typedef struct {
    int32_t x;      /* dot center X */
    int32_t y;      /* dot center Y */
    int32_t radius;
} hud_dot_t;

typedef struct {
    hud_box_t  boxes[HUD_MAX_BOXES];
    uint32_t   box_count;
    wchar_t    callout[HUD_CALLOUT_CAP];
    hud_mode_t mode;
    bool       live_streaming;
    bool       enabled;
} hud_state_t;

typedef struct {
    HWND    hwnd;
    int32_t width;
    int32_t height;
} hud_window_t;

/* ---- Pure state / layout functions (zero Win32 calls, zero heap) -------- */

bool hud_init(hud_state_t *st);
bool hud_set_mode(hud_state_t *st, hud_mode_t mode);
bool hud_set_streaming(hud_state_t *st, bool live);
bool hud_set_callout(hud_state_t *st, const wchar_t *text);
bool hud_add_box(hud_state_t *st, hud_box_t box);
void hud_clear_boxes(hud_state_t *st);
bool hud_clamp_box(hud_box_t *box, int32_t screen_w, int32_t screen_h);
bool hud_compute_live_dot(const hud_state_t *st,
                          int32_t screen_w,
                          int32_t screen_h,
                          hud_dot_t *out);

/* ---- Win32 GDI layered click-through window helpers --------------------- */

bool hud_create_window(hud_window_t *win,
                       int32_t x,
                       int32_t y,
                       int32_t width,
                       int32_t height);
bool hud_render(hud_window_t *win, const hud_state_t *st);
void hud_destroy_window(hud_window_t *win);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_HUD_H */
