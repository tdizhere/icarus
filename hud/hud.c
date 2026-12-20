/*
 * hud.c - layered click-through GDI GUIDE HUD (Ticket TKT-015).
 * Pure C11 + Win32 GDI, zero heap allocation, zero DB, 0 MB VRAM.
 */
#include "hud.h"

#include <string.h>
#include <wchar.h>

/* ========================================================================= */
/* Pure state / layout                                                       */
/* ========================================================================= */

bool hud_init(hud_state_t *st)
{
    if (!st) {
        return false;
    }
    memset(st, 0, sizeof(*st));
    st->mode           = HUD_MODE_GUIDE;
    st->live_streaming = false;
    st->enabled        = true;
    st->box_count      = 0u;
    st->callout[0]     = L'\0';
    return true;
}

bool hud_set_mode(hud_state_t *st, hud_mode_t mode)
{
    if (!st) {
        return false;
    }
    if (mode != HUD_MODE_GUIDE &&
        mode != HUD_MODE_EXECUTE &&
        mode != HUD_MODE_PAUSED) {
        return false;
    }
    st->mode = mode;
    return true;
}

bool hud_set_streaming(hud_state_t *st, bool live)
{
    if (!st) {
        return false;
    }
    st->live_streaming = live;
    return true;
}

bool hud_set_callout(hud_state_t *st, const wchar_t *text)
{
    size_t i;
    bool truncated = false;

    if (!st) {
        return false;
    }
    if (!text) {
        st->callout[0] = L'\0';
        return true;
    }
    for (i = 0u; i < HUD_CALLOUT_CAP - 1u && text[i] != L'\0'; ++i) {
        st->callout[i] = text[i];
    }
    if (text[i] != L'\0') {
        truncated = true;
    }
    st->callout[i] = L'\0';
    return !truncated;
}

bool hud_add_box(hud_state_t *st, hud_box_t box)
{
    if (!st) {
        return false;
    }
    if (box.w <= 0 || box.h <= 0) {
        return false;
    }
    if (st->box_count >= HUD_MAX_BOXES) {
        return false;
    }
    st->boxes[st->box_count] = box;
    st->box_count++;
    return true;
}

void hud_clear_boxes(hud_state_t *st)
{
    if (!st) {
        return;
    }
    st->box_count = 0u;
}

bool hud_clamp_box(hud_box_t *box, int32_t screen_w, int32_t screen_h)
{
    int64_t x, y, w, h;

    if (!box || screen_w <= 0 || screen_h <= 0) {
        return false;
    }
    if (box->w <= 0 || box->h <= 0) {
        return false;
    }

    w = (int64_t)box->w;
    h = (int64_t)box->h;
    x = (int64_t)box->x;
    y = (int64_t)box->y;

    if (w > (int64_t)screen_w) {
        w = (int64_t)screen_w;
    }
    if (h > (int64_t)screen_h) {
        h = (int64_t)screen_h;
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (x + w > (int64_t)screen_w) {
        x = (int64_t)screen_w - w;
    }
    if (y + h > (int64_t)screen_h) {
        y = (int64_t)screen_h - h;
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }

    box->x = (int32_t)x;
    box->y = (int32_t)y;
    box->w = (int32_t)w;
    box->h = (int32_t)h;
    return true;
}

bool hud_compute_live_dot(const hud_state_t *st,
                          int32_t screen_w,
                          int32_t screen_h,
                          hud_dot_t *out)
{
    int32_t r, x, y, max_r;

    if (!out) {
        return false;
    }
    out->x = 0;
    out->y = 0;
    out->radius = 0;

    if (!st || !st->enabled || !st->live_streaming ||
        st->mode == HUD_MODE_PAUSED) {
        return false;
    }
    if (screen_w <= 0 || screen_h <= 0) {
        return false;
    }

    r = HUD_LIVE_DOT_RADIUS;
    max_r = screen_w / 2;
    if (r > max_r) {
        r = max_r;
    }
    max_r = screen_h / 2;
    if (r > max_r) {
        r = max_r;
    }
    if (r < 1) {
        r = 1;
    }

    x = screen_w - HUD_LIVE_DOT_MARGIN - r;
    if (x < r) {
        x = r;
    }
    if (x > screen_w - r) {
        x = screen_w - r;
    }
    if (x < 0) {
        x = 0;
    }

    y = HUD_LIVE_DOT_MARGIN + r;
    if (y < r) {
        y = r;
    }
    if (y > screen_h - r) {
        y = screen_h - r;
    }
    if (y < 0) {
        y = 0;
    }

    out->x = x;
    out->y = y;
    out->radius = r;
    return true;
}

/* ========================================================================= */
/* Win32 GDI layered click-through window                                    */
/* ========================================================================= */

static const wchar_t HUD_WND_CLASS[] = L"SkydiveHudOverlayClass";
static bool g_hud_class_registered = false;

static LRESULT CALLBACK hud_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool hud_create_window(hud_window_t *win,
                       int32_t x,
                       int32_t y,
                       int32_t width,
                       int32_t height)
{
    WNDCLASSEXW wc;
    HWND hwnd;
    DWORD ex_style;

    if (!win) {
        return false;
    }
    memset(win, 0, sizeof(*win));
    if (width <= 0 || height <= 0) {
        return false;
    }

    if (!g_hud_class_registered) {
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = 0;
        wc.lpfnWndProc   = hud_wnd_proc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = GetModuleHandleW(NULL);
        wc.hIcon         = NULL;
        wc.hCursor       = NULL;
        wc.hbrBackground = NULL;
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = HUD_WND_CLASS;
        wc.hIconSm       = NULL;
        if (!RegisterClassExW(&wc)) {
            if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                return false;
            }
        }
        g_hud_class_registered = true;
    }

    ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

    hwnd = CreateWindowExW(ex_style,
                           HUD_WND_CLASS,
                           L"Skydive HUD",
                           WS_POPUP,
                           x, y, width, height,
                           NULL, NULL,
                           GetModuleHandleW(NULL),
                           NULL);
    if (!hwnd) {
        return false;
    }

    if (!SetLayeredWindowAttributes(hwnd, RGB(0, 0, 0), 0, LWA_COLORKEY)) {
        DestroyWindow(hwnd);
        return false;
    }

    win->hwnd   = hwnd;
    win->width  = width;
    win->height = height;

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return true;
}

bool hud_render(hud_window_t *win, const hud_state_t *st)
{
    HDC dc;
    RECT full;
    HBRUSH black;
    COLORREF box_color;
    HPEN pen;
    HGDIOBJ old_pen;
    HGDIOBJ old_brush;
    uint32_t i;
    hud_dot_t dot;

    if (!win || !win->hwnd || !st) {
        return false;
    }

    dc = GetDC(win->hwnd);
    if (!dc) {
        return false;
    }

    full.left   = 0;
    full.top    = 0;
    full.right  = win->width;
    full.bottom = win->height;
    black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    FillRect(dc, &full, black);

    if (st->enabled) {
        if (st->mode == HUD_MODE_GUIDE) {
            box_color = RGB(0, 255, 0);
        } else if (st->mode == HUD_MODE_EXECUTE) {
            box_color = RGB(255, 200, 0);
        } else {
            box_color = RGB(160, 160, 160);
        }

        pen = CreatePen(PS_SOLID, HUD_BOX_BORDER_PX, box_color);
        if (pen) {
            old_pen = SelectObject(dc, pen);
            old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            for (i = 0u; i < st->box_count && i < HUD_MAX_BOXES; ++i) {
                hud_box_t b = st->boxes[i];
                if (!hud_clamp_box(&b, win->width, win->height)) {
                    continue;
                }
                Rectangle(dc, b.x, b.y, b.x + b.w, b.y + b.h);
            }
            SelectObject(dc, old_brush);
            SelectObject(dc, old_pen);
            DeleteObject(pen);
        }

        if (st->callout[0] != L'\0') {
            int text_y = win->height - 24;
            if (text_y < 0) {
                text_y = 0;
            }
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            TextOutW(dc, HUD_LIVE_DOT_MARGIN, text_y,
                     st->callout, (int)wcslen(st->callout));
        }

        if (hud_compute_live_dot(st, win->width, win->height, &dot)) {
            HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
            if (red) {
                old_brush = SelectObject(dc, red);
                Ellipse(dc, dot.x - dot.radius, dot.y - dot.radius,
                        dot.x + dot.radius + 1, dot.y + dot.radius + 1);
                SelectObject(dc, old_brush);
                DeleteObject(red);
            }
        }
    }

    ReleaseDC(win->hwnd, dc);
    InvalidateRect(win->hwnd, NULL, FALSE);
    UpdateWindow(win->hwnd);
    return true;
}

void hud_destroy_window(hud_window_t *win)
{
    if (!win) {
        return;
    }
    if (win->hwnd) {
        DestroyWindow(win->hwnd);
    }
    memset(win, 0, sizeof(*win));
}
