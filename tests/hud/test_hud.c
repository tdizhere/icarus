/*
 * test_hud.c - deterministic test suite for layered click-through GDI HUD
 * (Ticket TKT-015). Pure C11, zero heap in module under test.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define PSAPI_VERSION 2

#include <windows.h>
#include <psapi.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "hud.h"

static int g_pass = 0;
static int g_fail = 0;
static hud_state_t g_st;

static void check(bool ok, const char *name)
{
    if (ok) {
        ++g_pass;
        printf("[PASS] %s\n", name);
    } else {
        ++g_fail;
        printf("[FAIL] %s\n", name);
    }
}

static size_t get_rss_bytes(void)
{
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof(pmc));
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return 0u;
    }
    return (size_t)pmc.WorkingSetSize;
}

static hud_box_t mkbox(int32_t x, int32_t y, int32_t w, int32_t h)
{
    hud_box_t b;
    b.x = x;
    b.y = y;
    b.w = w;
    b.h = h;
    return b;
}

/* 1. init defaults */
static void test_01_init(void)
{
    memset(&g_st, 0xAA, sizeof(g_st));
    check(hud_init(&g_st), "1.1 hud_init returns true");
    check(g_st.mode == HUD_MODE_GUIDE, "1.2 default mode GUIDE");
    check(g_st.live_streaming == false, "1.3 default not streaming");
    check(g_st.enabled == true, "1.4 default enabled");
    check(g_st.box_count == 0u, "1.5 default zero boxes");
    check(g_st.callout[0] == L'\0', "1.6 default callout empty");
    check(!hud_init(NULL), "1.7 hud_init(NULL) false");
}

/* 2. mode transitions */
static void test_02_modes(void)
{
    hud_init(&g_st);
    check(hud_set_mode(&g_st, HUD_MODE_EXECUTE) &&
          g_st.mode == HUD_MODE_EXECUTE, "2.1 GUIDE -> EXECUTE");
    check(hud_set_mode(&g_st, HUD_MODE_PAUSED) &&
          g_st.mode == HUD_MODE_PAUSED, "2.2 EXECUTE -> PAUSED");
    check(hud_set_mode(&g_st, HUD_MODE_GUIDE) &&
          g_st.mode == HUD_MODE_GUIDE, "2.3 PAUSED -> GUIDE");
    check(hud_set_mode(&g_st, HUD_MODE_EXECUTE) &&
          g_st.mode == HUD_MODE_EXECUTE, "2.4 GUIDE -> EXECUTE again");
    check(!hud_set_mode(&g_st, (hud_mode_t)99) &&
          g_st.mode == HUD_MODE_EXECUTE, "2.5 invalid mode rejected, state kept");
    check(!hud_set_mode(&g_st, (hud_mode_t)-1) &&
          g_st.mode == HUD_MODE_EXECUTE, "2.6 negative mode rejected");
    check(!hud_set_mode(NULL, HUD_MODE_GUIDE), "2.7 set_mode(NULL) false");
}

/* 3. streaming flag */
static void test_03_streaming(void)
{
    hud_init(&g_st);
    check(hud_set_streaming(&g_st, true) && g_st.live_streaming,
          "3.1 streaming on");
    check(hud_set_streaming(&g_st, false) && !g_st.live_streaming,
          "3.2 streaming off");
    check(!hud_set_streaming(NULL, true), "3.3 set_streaming(NULL) false");
}

/* 4. callout copy / truncation / bounds */
static void test_04_callout(void)
{
    wchar_t long_text[HUD_CALLOUT_CAP + 40u];
    size_t i;

    hud_init(&g_st);
    check(hud_set_callout(&g_st, L"Click Next") &&
          wcscmp(g_st.callout, L"Click Next") == 0,
          "4.1 callout copied");
    check(hud_set_callout(&g_st, NULL) && g_st.callout[0] == L'\0',
          "4.2 NULL callout clears");
    check(hud_set_callout(&g_st, L"") && g_st.callout[0] == L'\0',
          "4.3 empty callout clears");
    check(!hud_set_callout(NULL, L"x"), "4.4 set_callout(NULL) false");

    for (i = 0u; i < HUD_CALLOUT_CAP + 39u; ++i) {
        long_text[i] = L'A';
    }
    long_text[HUD_CALLOUT_CAP + 39u] = L'\0';
    check(!hud_set_callout(&g_st, long_text),
          "4.5 overlong callout reports truncation");
    check(wcslen(g_st.callout) == HUD_CALLOUT_CAP - 1u,
          "4.6 truncated length == cap-1");
    check(g_st.callout[HUD_CALLOUT_CAP - 1u] == L'\0',
          "4.7 truncated callout NUL-terminated");

    {
        wchar_t exact[HUD_CALLOUT_CAP];
        for (i = 0u; i < HUD_CALLOUT_CAP - 1u; ++i) {
            exact[i] = L'B';
        }
        exact[HUD_CALLOUT_CAP - 1u] = L'\0';
        check(hud_set_callout(&g_st, exact) &&
              wcscmp(g_st.callout, exact) == 0,
              "4.8 exact-capacity callout fits");
    }
}

/* 5. box add / overflow / clear */
static void test_05_boxes(void)
{
    uint32_t i;
    bool ok;

    hud_init(&g_st);
    check(!hud_add_box(&g_st, mkbox(0, 0, 0, 10)),
          "5.1 zero-width box rejected");
    check(!hud_add_box(&g_st, mkbox(0, 0, 10, -1)),
          "5.2 negative-height box rejected");
    check(g_st.box_count == 0u, "5.3 rejected boxes not counted");

    ok = true;
    for (i = 0u; i < HUD_MAX_BOXES; ++i) {
        if (!hud_add_box(&g_st, mkbox((int32_t)(i * 10), (int32_t)(i * 5),
                                      (int32_t)(40 + i), 30))) {
            ok = false;
        }
    }
    check(ok, "5.4 add 16 boxes succeeds");
    check(g_st.box_count == HUD_MAX_BOXES, "5.5 count == 16");
    check(g_st.boxes[0].x == 0 && g_st.boxes[15].x == 150,
          "5.6 box order preserved");

    check(!hud_add_box(&g_st, mkbox(1, 1, 10, 10)),
          "5.7 17th box rejected (overflow)");
    check(g_st.box_count == HUD_MAX_BOXES, "5.8 count stays 16 after overflow");
    check(g_st.boxes[15].x == 150 && g_st.boxes[15].w == 55,
          "5.9 overflow does not overwrite slot 15");

    hud_clear_boxes(&g_st);
    check(g_st.box_count == 0u, "5.10 clear resets count");
    check(hud_add_box(&g_st, mkbox(5, 6, 7, 8)) &&
          g_st.box_count == 1u && g_st.boxes[0].x == 5,
          "5.11 add works after clear");
    hud_clear_boxes(NULL);
    check(true, "5.12 clear(NULL) safe");
    check(!hud_add_box(NULL, mkbox(0, 0, 10, 10)),
          "5.13 add_box(NULL) false");
}

/* 6. clamping to screen domain */
static void test_06_clamp(void)
{
    hud_box_t b;

    b = mkbox(10, 20, 100, 50);
    check(hud_clamp_box(&b, 1920, 1080) &&
          b.x == 10 && b.y == 20 && b.w == 100 && b.h == 50,
          "6.1 in-bounds box unchanged");

    b = mkbox(-30, -40, 100, 50);
    check(hud_clamp_box(&b, 1920, 1080) &&
          b.x == 0 && b.y == 0 && b.w == 100 && b.h == 50,
          "6.2 negative origin clamped to 0,0");

    b = mkbox(1900, 1060, 100, 50);
    check(hud_clamp_box(&b, 1920, 1080) &&
          b.x == 1820 && b.y == 1030 && b.x + b.w == 1920 &&
          b.y + b.h == 1080,
          "6.3 right/bottom overflow shifted inside");

    b = mkbox(50, 50, 5000, 4000);
    check(hud_clamp_box(&b, 1920, 1080) &&
          b.x == 0 && b.y == 0 && b.w == 1920 && b.h == 1080,
          "6.4 oversized box clamped to screen size");

    b = mkbox(INT32_MAX, INT32_MAX, 100, 100);
    check(hud_clamp_box(&b, 1920, 1080) &&
          b.x == 1820 && b.y == 980 && b.x + b.w == 1920 &&
          b.y + b.h == 1080,
          "6.5 extreme origin clamped without overflow");

    b = mkbox(0, 0, 0, 10);
    check(!hud_clamp_box(&b, 1920, 1080), "6.6 zero width invalid");
    b = mkbox(0, 0, 10, 10);
    check(!hud_clamp_box(&b, 0, 1080), "6.7 zero screen width invalid");
    check(!hud_clamp_box(&b, 1920, -5), "6.8 negative screen height invalid");
    check(!hud_clamp_box(NULL, 1920, 1080), "6.9 NULL box false");
}

/* 7. live-dot visibility and placement */
static void test_07_live_dot(void)
{
    hud_dot_t d;

    hud_init(&g_st);
    d.x = 99; d.y = 99; d.radius = 99;
    check(!hud_compute_live_dot(&g_st, 1920, 1080, &d),
          "7.1 dot hidden when not streaming");
    check(d.x == 0 && d.y == 0 && d.radius == 0,
          "7.2 hidden dot output zeroed");

    hud_set_streaming(&g_st, true);
    check(hud_compute_live_dot(&g_st, 1920, 1080, &d),
          "7.3 dot visible in GUIDE while streaming");
    check(d.radius == HUD_LIVE_DOT_RADIUS &&
          d.x == 1920 - HUD_LIVE_DOT_MARGIN - HUD_LIVE_DOT_RADIUS &&
          d.y == HUD_LIVE_DOT_MARGIN + HUD_LIVE_DOT_RADIUS,
          "7.4 dot placed top-right with margin");

    hud_set_mode(&g_st, HUD_MODE_EXECUTE);
    check(hud_compute_live_dot(&g_st, 1920, 1080, &d),
          "7.5 dot visible in EXECUTE while streaming");

    hud_set_mode(&g_st, HUD_MODE_PAUSED);
    check(!hud_compute_live_dot(&g_st, 1920, 1080, &d),
          "7.6 dot hidden in PAUSED");

    hud_set_mode(&g_st, HUD_MODE_GUIDE);
    g_st.enabled = false;
    check(!hud_compute_live_dot(&g_st, 1920, 1080, &d),
          "7.7 dot hidden when disabled");

    g_st.enabled = true;
    check(hud_compute_live_dot(&g_st, 40, 30, &d) &&
          d.x - d.radius >= 0 && d.x + d.radius < 40 &&
          d.y - d.radius >= 0 && d.y + d.radius < 30,
          "7.8 dot stays inside small screen");

    check(!hud_compute_live_dot(&g_st, 0, 30, &d),
          "7.9 zero-width screen rejected");
    check(!hud_compute_live_dot(&g_st, 40, 30, NULL),
          "7.10 NULL output rejected");
    check(!hud_compute_live_dot(NULL, 40, 30, &d),
          "7.11 NULL state rejected");
}

/* 8. footprint */
static void test_08_footprint(void)
{
    check(sizeof(hud_state_t) < 4096u,
          "8.1 sizeof(hud_state_t) << 1 MB");
    check(sizeof(hud_state_t) * 1000u < 1024u * 1024u,
          "8.2 1000 states still < 1 MB");
}

/* 9. Win32 layered click-through window */
static void test_09_win32(void)
{
    hud_window_t win;
    LONG_PTR ex;
    const LONG_PTR need = WS_EX_LAYERED | WS_EX_TRANSPARENT |
                          WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                          WS_EX_NOACTIVATE;

    hud_init(&g_st);
    hud_add_box(&g_st, mkbox(20, 20, 120, 60));
    hud_add_box(&g_st, mkbox(-50, 10, 80, 40));
    hud_set_callout(&g_st, L"Step 1: click Next");
    hud_set_streaming(&g_st, true);

    check(!hud_create_window(&win, 0, 0, 0, 100),
          "9.1 zero-size window rejected");
    check(hud_create_window(&win, 100, 100, 320, 200),
          "9.2 layered window created");
    check(win.hwnd != NULL && IsWindow(win.hwnd),
          "9.3 window handle valid");

    ex = (LONG_PTR)GetWindowLongPtrW(win.hwnd, GWL_EXSTYLE);
    check((ex & need) == need,
          "9.4 click-through layered topmost tool noactivate styles");

    check(hud_render(&win, &g_st), "9.5 hud_render succeeds");
    hud_set_mode(&g_st, HUD_MODE_PAUSED);
    check(hud_render(&win, &g_st), "9.6 hud_render PAUSED succeeds");
    g_st.enabled = false;
    check(hud_render(&win, &g_st), "9.7 hud_render disabled clears");

    hud_destroy_window(&win);
    check(win.hwnd == NULL && win.width == 0 && win.height == 0,
          "9.8 destroy clears window struct");
    hud_destroy_window(NULL);
    check(true, "9.9 destroy(NULL) safe");

    check(!hud_render(NULL, &g_st), "9.10 render(NULL window) false");
    check(!hud_render(&win, &g_st), "9.11 render destroyed window false");
    check(!hud_render(&win, NULL), "9.12 render(NULL state) false");
}

/* 10. RSS budget */
static void test_10_rss(void)
{
    size_t rss = get_rss_bytes();
    printf("NOTE: RSS = %lu bytes (%.2f MB)\n",
           (unsigned long)rss, (double)rss / (1024.0 * 1024.0));
    check(rss > 0u && rss < HUD_MAX_RAM_BYTES,
          "10.1 process RSS << 20 MB");
}

int main(void)
{
    printf("== TKT-015 HUD test suite ==\n");
    test_01_init();
    test_02_modes();
    test_03_streaming();
    test_04_callout();
    test_05_boxes();
    test_06_clamp();
    test_07_live_dot();
    test_08_footprint();
    test_09_win32();
    test_10_rss();
    printf("== SUMMARY: %d PASS, %d FAIL ==\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
