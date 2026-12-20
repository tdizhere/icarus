/*
 * test_hooks_audio.c - deterministic CI test suite for hooks_audio.h.
 * Pure C11, zero heap allocation, NO live desktop hook grab.
 */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "hooks_audio.h"

#define QPC_FREQ     10000000LL
#define TICKS_PER_MS (QPC_FREQ / 1000LL)
#define ESC_MS       500LL
#define FRAME_LEN    160u /* 10 ms at 16 kHz */
#define PI_F         3.14159265358979323846

static int g_total  = 0;
static int g_failed = 0;

/* Static buffers to verify total footprint stays well under 1 MB. */
static ha_pcm_ring_1s_t  g_ring_1s;
static ha_input_state_t  g_input;
static ha_hooks_handle_t g_hooks;
static ha_vad_state_t    g_vad;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) {
        ++g_failed;
    }
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
}

static ha_key_event_t make_key(uint32_t msg, uint32_t vk, uint32_t flags, int64_t qpc)
{
    ha_key_event_t ev;
    ev.msg = msg;
    ev.vk_code = vk;
    ev.scan_code = 0;
    ev.flags = flags;
    ev.qpc_tick = qpc;
    return ev;
}

static ha_mouse_event_t make_mouse(uint32_t msg, int32_t x, int32_t y,
                                   uint32_t flags, int64_t qpc)
{
    ha_mouse_event_t ev;
    ev.msg = msg;
    ev.x = x;
    ev.y = y;
    ev.mouse_data = 0;
    ev.flags = flags;
    ev.qpc_tick = qpc;
    return ev;
}

static void fill_sine(int16_t *buf, size_t n, double freq_hz, double amp, size_t sample_offset)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        double t = (double)(sample_offset + i) / (double)HA_AUDIO_SAMPLE_RATE;
        double v = amp * sin(2.0 * PI_F * freq_hz * t);
        if (v > 32767.0) v = 32767.0;
        if (v < -32768.0) v = -32768.0;
        buf[i] = (int16_t)v;
    }
}

/* ------------------------------------------------------------------------- */
/* 1. Injected key/mouse ignored                                             */
/* ------------------------------------------------------------------------- */
static void test_01_injected_ignored(void)
{
    sg_control_state_t ctrl;
    ha_key_event_t k;
    ha_mouse_event_t m;
    uint32_t r;

    printf("\n== Group 1: Injected events ignored ==\n");
    sg_control_init(&ctrl, QPC_FREQ, ESC_MS);
    ha_input_init(&g_input, &ctrl, HA_PTT_HOLD);

    k = make_key(HA_WM_KEYDOWN, 'A', HA_KEY_FLAG_INJECTED, 1000 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check(r == HA_EV_IGNORED_INJECT, "1.1 injected key returns HA_EV_IGNORED_INJECT");
    check(ctrl.human_preempt == 0 && ctrl.epoch == 0,
          "1.2 injected key does not preempt or bump epoch");

    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, HA_KEY_FLAG_LOWER_IL_INJECTED, 1050 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, HA_KEY_FLAG_INJECTED, 1100 * TICKS_PER_MS);
    r |= ha_handle_key_event(&g_input, &k);
    check(r == HA_EV_IGNORED_INJECT && ctrl.kill_active == 0 && ctrl.epoch == 0,
          "1.3 injected double-Escape ignored (no kill, no preempt)");

    k = make_key(HA_WM_KEYDOWN, HA_VK_LCONTROL, HA_KEY_FLAG_INJECTED, 1200 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, HA_KEY_FLAG_INJECTED, 1210 * TICKS_PER_MS);
    r |= ha_handle_key_event(&g_input, &k);
    check(!ha_is_ptt_active(&g_input) && r == HA_EV_IGNORED_INJECT,
          "1.4 injected Ctrl+Space does not engage PTT");

    m = make_mouse(HA_WM_MOUSEMOVE, 400, 300, HA_MOUSE_FLAG_INJECTED, 1300 * TICKS_PER_MS);
    r = ha_handle_mouse_event(&g_input, &m);
    check(r == HA_EV_IGNORED_INJECT && ctrl.human_preempt == 0 && ctrl.epoch == 0,
          "1.5 injected MOUSEMOVE ignored");

    m = make_mouse(HA_WM_LBUTTONDOWN, 400, 300, HA_MOUSE_FLAG_LOWER_IL_INJECTED, 1310 * TICKS_PER_MS);
    r = ha_handle_mouse_event(&g_input, &m);
    check(r == HA_EV_IGNORED_INJECT && ctrl.human_preempt == 0 && ctrl.epoch == 0,
          "1.6 lower-IL injected LBUTTONDOWN ignored");
}

/* ------------------------------------------------------------------------- */
/* 2. Physical key/mouse preemption + safety_gate integration                */
/* ------------------------------------------------------------------------- */
static void test_02_physical_preempt(void)
{
    sg_control_state_t ctrl;
    sg_request_t req;
    sg_decision_t dec;
    ha_key_event_t k;
    ha_mouse_event_t m;
    uint32_t r;
    int64_t t = 2000 * TICKS_PER_MS;

    printf("\n== Group 2: Physical override preemption ==\n");
    sg_control_init(&ctrl, QPC_FREQ, ESC_MS);
    ha_input_init(&g_input, &ctrl, HA_PTT_HOLD);

    k = make_key(HA_WM_KEYDOWN, 'X', 0, t);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1 && ctrl.epoch == 1,
          "2.1 physical key sets human_preempt and bumps epoch");

    memset(&req, 0, sizeof(req));
    req.intent_id = 1;
    req.issued_epoch = 0;
    req.issued_qpc = t;
    req.max_age_ms = 2000;
    req.action = SG_ACT_GUI_INPUT;
    req.declared_scope = SG_SCOPE_APP;
    dec = sg_evaluate(&ctrl, &req, t);
    check(dec.verdict == SG_DENY_PREEMPTED,
          "2.2 safety_gate denies GUI_INPUT after physical key override");

    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    m = make_mouse(HA_WM_MOUSEMOVE, 100, 100, 0, t + 10);
    r = ha_handle_mouse_event(&g_input, &m);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1 && ctrl.epoch == 1,
          "2.3 physical MOUSEMOVE preempts immediately (threshold=0)");

    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    m = make_mouse(HA_WM_LBUTTONDOWN, 100, 100, 0, t + 20);
    r = ha_handle_mouse_event(&g_input, &m);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1 && ctrl.epoch == 1,
          "2.4 physical LBUTTONDOWN preempts and bumps epoch");

    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    m = make_mouse(HA_WM_MOUSEWHEEL, 100, 100, 0, t + 30);
    r = ha_handle_mouse_event(&g_input, &m);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1 && ctrl.epoch == 1,
          "2.5 physical MOUSEWHEEL preempts and bumps epoch");

    /* Threshold slow-drag accumulation + extreme int32 delta (no overflow) */
    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    ha_input_set_mouse_threshold(&g_input, 10);
    m = make_mouse(HA_WM_MOUSEMOVE, 100, 100, 0, t + 40);
    r = ha_handle_mouse_event(&g_input, &m);
    check(r == HA_EV_NONE && ctrl.human_preempt == 0,
          "2.6 threshold>0 seeds anchor without preempting");

    m = make_mouse(HA_WM_MOUSEMOVE, 105, 100, 0, t + 50);
    r = ha_handle_mouse_event(&g_input, &m);
    check(r == HA_EV_NONE && ctrl.human_preempt == 0,
          "2.7 sub-threshold move (5 px < 10 px) ignored");

    m = make_mouse(HA_WM_MOUSEMOVE, 110, 100, 0, t + 60);
    r = ha_handle_mouse_event(&g_input, &m);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1,
          "2.8 cumulative slow drag (10 px from anchor) preempts");

    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    m = make_mouse(HA_WM_MOUSEMOVE, INT_MIN, INT_MIN, 0, t + 70);
    (void)ha_handle_mouse_event(&g_input, &m);
    m = make_mouse(HA_WM_MOUSEMOVE, INT_MAX, INT_MAX, 0, t + 80);
    r = ha_handle_mouse_event(&g_input, &m);
    check((r & HA_EV_PREEMPTED) != 0 && ctrl.human_preempt == 1,
          "2.9 extreme INT_MIN->INT_MAX mouse delta overflow-safe");

    /* Plain Space without Ctrl must preempt */
    sg_control_reset(&ctrl);
    ha_input_reset(&g_input);
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 90);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PREEMPTED) != 0 && !ha_is_ptt_active(&g_input),
          "2.10 plain Space preempts instead of starting PTT");
}

/* ------------------------------------------------------------------------- */
/* 3. Ctrl+Space PTT hold & toggle transitions                               */
/* ------------------------------------------------------------------------- */
static void test_03_ptt_transitions(void)
{
    sg_control_state_t ctrl;
    ha_key_event_t k;
    uint32_t r;
    int64_t t = 3000 * TICKS_PER_MS;

    printf("\n== Group 3: Ctrl+Space PTT hold & toggle ==\n");
    sg_control_init(&ctrl, QPC_FREQ, ESC_MS);
    ha_input_init(&g_input, &ctrl, HA_PTT_HOLD);

    k = make_key(HA_WM_KEYDOWN, HA_VK_LCONTROL, 0, t);
    r = ha_handle_key_event(&g_input, &k);
    check(r == HA_EV_NONE && !ha_is_ptt_active(&g_input) && ctrl.human_preempt == 0,
          "3.1 bare LCtrl down does not preempt or start PTT");

    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 10 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STARTED) != 0 && (r & HA_EV_SWALLOW) != 0 &&
          ha_is_ptt_active(&g_input) && ctrl.human_preempt == 0,
          "3.2 hold mode: Ctrl+Space down starts PTT, swallows, no preempt");

    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 200 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STARTED) == 0 && (r & HA_EV_PTT_STOPPED) == 0 &&
          (r & HA_EV_SWALLOW) != 0 && ha_is_ptt_active(&g_input),
          "3.3 hold mode: Space auto-repeat suppressed cleanly");

    k = make_key(HA_WM_KEYUP, HA_VK_SPACE, 0, t + 400 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STOPPED) != 0 && (r & HA_EV_SWALLOW) != 0 &&
          !ha_is_ptt_active(&g_input),
          "3.4 hold mode: Space up stops PTT and swallows");

    /* Releasing Ctrl before Space also stops hold PTT safely */
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 500 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYUP, HA_VK_LCONTROL, 0, t + 550 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STOPPED) != 0 && !ha_is_ptt_active(&g_input),
          "3.5 hold mode: Ctrl up before Space stops PTT");

    k = make_key(HA_WM_KEYUP, HA_VK_SPACE, 0, t + 560 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_SWALLOW) != 0 && (r & HA_EV_PTT_STOPPED) == 0,
          "3.6 hold mode: trailing Space up swallowed without double-stop");

    /* Toggle mode */
    ha_input_init(&g_input, &ctrl, HA_PTT_TOGGLE);
    k = make_key(HA_WM_KEYDOWN, HA_VK_RCONTROL, 0, t + 600 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 610 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STARTED) != 0 && ha_is_ptt_active(&g_input),
          "3.7 toggle mode: first Ctrl+Space starts PTT");

    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 650 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STOPPED) == 0 && ha_is_ptt_active(&g_input),
          "3.8 toggle mode: auto-repeat does not toggle off");

    k = make_key(HA_WM_KEYUP, HA_VK_SPACE, 0, t + 660 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYUP, HA_VK_RCONTROL, 0, t + 670 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    check(ha_is_ptt_active(&g_input),
          "3.9 toggle mode: releasing keys keeps PTT active");

    k = make_key(HA_WM_KEYDOWN, HA_VK_CONTROL, 0, t + 800 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 810 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PTT_STOPPED) != 0 && !ha_is_ptt_active(&g_input),
          "3.10 toggle mode: second Ctrl+Space stops PTT");
    k = make_key(HA_WM_KEYUP, HA_VK_SPACE, 0, t + 820 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);

    /* Kill-switch blocks engaging PTT */
    ctrl.kill_active = 1;
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 900 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check(!ha_is_ptt_active(&g_input) && r == HA_EV_NONE,
          "3.11 active kill-switch blocks PTT start (fail-closed)");
}

/* ------------------------------------------------------------------------- */
/* 4. Double-Escape kill-switch inside vs outside 500 ms window              */
/* ------------------------------------------------------------------------- */
static void test_04_double_escape(void)
{
    sg_control_state_t ctrl;
    ha_key_event_t k;
    uint32_t r;
    int64_t t = 5000 * TICKS_PER_MS;

    printf("\n== Group 4: Double-Escape kill-switch ==\n");
    sg_control_init(&ctrl, QPC_FREQ, ESC_MS);
    ha_input_init(&g_input, &ctrl, HA_PTT_TOGGLE);

    /* Start PTT first so we can verify double-Esc disarms it. */
    k = make_key(HA_WM_KEYDOWN, HA_VK_LCONTROL, 0, t);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYDOWN, HA_VK_SPACE, 0, t + 5 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYUP, HA_VK_SPACE, 0, t + 10 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    k = make_key(HA_WM_KEYUP, HA_VK_LCONTROL, 0, t + 15 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);
    check(ha_is_ptt_active(&g_input), "4.1 PTT active prior to Escape test");

    /* First Esc press preempts but does not kill */
    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0, t + 100 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_PREEMPTED) != 0 && (r & HA_EV_KILL_TRIGGERED) == 0 &&
          ctrl.kill_active == 0 && ctrl.human_preempt == 1,
          "4.2 single Escape preempts without killing");

    /* Holding Esc (auto-repeat without key-up) must NOT kill */
    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0, t + 200 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check(r == HA_EV_NONE && ctrl.kill_active == 0,
          "4.3 held Escape auto-repeat does not falsely kill");

    k = make_key(HA_WM_KEYUP, HA_VK_ESCAPE, 0, t + 250 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);

    /* Second Esc press OUTSIDE 500 ms window (501 ms later) does NOT kill */
    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0, t + 601 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_KILL_TRIGGERED) == 0 && ctrl.kill_active == 0,
          "4.4 second Escape at 501 ms does not trigger kill");
    k = make_key(HA_WM_KEYUP, HA_VK_ESCAPE, 0, t + 650 * TICKS_PER_MS);
    (void)ha_handle_key_event(&g_input, &k);

    /* Third Esc press at 499 ms after the 601 ms press TRIGGERS kill */
    k = make_key(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0, t + 1100 * TICKS_PER_MS);
    r = ha_handle_key_event(&g_input, &k);
    check((r & HA_EV_KILL_TRIGGERED) != 0 && ctrl.kill_active == 1 &&
          !ha_is_ptt_active(&g_input),
          "4.5 double-Escape at 499 ms triggers kill-switch and clears PTT");

    /* Null / safe hook wrapper API guards (no live desktop hook grab) */
    memset(&g_hooks, 0, sizeof(g_hooks));
    check(!ha_hooks_install(NULL, &g_input), "4.6 ha_hooks_install(NULL) rejected");
    check(!ha_hooks_install(&g_hooks, NULL), "4.7 ha_hooks_install(NULL state) rejected");
    ha_hooks_remove(NULL);
    ha_hooks_remove(&g_hooks);
    check(g_hooks.installed == 0, "4.8 ha_hooks_remove on empty handle is safe");
}

/* ------------------------------------------------------------------------- */
/* 5. PCM ring wrap-around & overrun safety                                  */
/* ------------------------------------------------------------------------- */
static void test_05_pcm_ring(void)
{
    int16_t small_buf[10];
    ha_pcm_ring_t small_ring;
    int16_t wr[12];
    int16_t rd[12];
    int16_t chunk_w[7000];
    int16_t chunk_r[7000];
    size_t i, n, cycle;
    bool ok;

    printf("\n== Group 5: Fixed 1 s PCM ring wrap-around ==\n");
    check(!ha_pcm_ring_init(&small_ring, NULL, 10), "5.1 null storage rejected");
    check(!ha_pcm_ring_init(&small_ring, small_buf, 0), "5.2 zero capacity rejected");
    check(ha_pcm_ring_init(&small_ring, small_buf, 10),
          "5.3 non-pow2 caller ring init succeeds");

    for (i = 0; i < 12; ++i) wr[i] = (int16_t)(100 + (int)i);
    n = ha_pcm_ring_write(&small_ring, wr, 12);
    check(n == 10 && small_ring.dropped_samples == 2 &&
          ha_pcm_ring_available_read(&small_ring) == 10 &&
          ha_pcm_ring_available_write(&small_ring) == 0,
          "5.4 overrun drops excess (10 kept, 2 dropped, zero overwrite)");

    memset(rd, 0, sizeof(rd));
    n = ha_pcm_ring_read(&small_ring, rd, 6);
    ok = (n == 6);
    for (i = 0; i < 6; ++i) {
        if (rd[i] != (int16_t)(100 + (int)i)) ok = false;
    }
    check(ok && ha_pcm_ring_available_read(&small_ring) == 4,
          "5.5 partial FIFO read preserves first 6 samples");

    /* Write 8 across wrap boundary (only 6 fit -> 2 dropped) */
    for (i = 0; i < 8; ++i) wr[i] = (int16_t)(200 + (int)i);
    n = ha_pcm_ring_write(&small_ring, wr, 8);
    check(n == 6 && small_ring.dropped_samples == 4,
          "5.6 wrapped write fills exact 6 slots, drops 2");

    memset(rd, 0, sizeof(rd));
    n = ha_pcm_ring_read(&small_ring, rd, 12);
    ok = (n == 10);
    for (i = 0; i < 4; ++i) {
        if (rd[i] != (int16_t)(106 + (int)i)) ok = false;
    }
    for (i = 0; i < 6; ++i) {
        if (rd[4 + i] != (int16_t)(200 + (int)i)) ok = false;
    }
    check(ok && ha_pcm_ring_available_read(&small_ring) == 0,
          "5.7 wrapped read returns exact 10 uncorrupted FIFO samples");

    /* Fixed 1-second 16 kHz mono ring (32,000 B payload) stress wrap-around */
    check(ha_pcm_ring_1s_init(&g_ring_1s), "5.8 ha_pcm_ring_1s_init succeeds");
    check(sizeof(g_ring_1s.storage) == 32000u,
          "5.9 1 s ring payload is exact 32,000 bytes (16 kHz int16)");

    ok = true;
    for (cycle = 0; cycle < 10; ++cycle) {
        int16_t base = (int16_t)(cycle * 1000 - 5000);
        for (i = 0; i < 7000; ++i) {
            chunk_w[i] = (int16_t)(base + (int)(i % 997));
        }
        if (ha_pcm_ring_write(&g_ring_1s.ring, chunk_w, 7000) != 7000) ok = false;
        memset(chunk_r, 0, sizeof(chunk_r));
        if (ha_pcm_ring_read(&g_ring_1s.ring, chunk_r, 7000) != 7000) ok = false;
        if (memcmp(chunk_w, chunk_r, sizeof(chunk_w)) != 0) ok = false;
    }
    check(ok && g_ring_1s.ring.dropped_samples == 0,
          "5.10 10x 7000-sample wrap cycles (70k samples) bit-exact");
}

/* ------------------------------------------------------------------------- */
/* 6. Energy + ZCR VAD transitions & hangover                                */
/* ------------------------------------------------------------------------- */
static void test_06_vad(void)
{
    ha_vad_config_t cfg;
    ha_vad_result_t res;
    int16_t silence[FRAME_LEN];
    int16_t speech[FRAME_LEN];
    int16_t dc[FRAME_LEN];
    int16_t nyquist[FRAME_LEN];
    int16_t min_val[1] = { INT16_MIN };
    size_t i, offset = 0;
    bool ok;

    printf("\n== Group 6: Energy/ZCR VAD transitions ==\n");
    cfg = ha_vad_default_config();
    cfg.attack_frames = 2u;
    cfg.hangover_frames = 3u;
    check(ha_vad_init(&g_vad, &cfg), "6.1 ha_vad_init valid config succeeds");

    {
        ha_vad_config_t bad = cfg;
        bad.zcr_min = 0.8f;
        bad.zcr_max = 0.2f;
        check(!ha_vad_init(&g_vad, &bad), "6.2 inverted ZCR config rejected");
        bad = cfg;
        bad.rms_threshold = NAN;
        check(!ha_vad_init(&g_vad, &bad), "6.3 NaN rms_threshold rejected");
        check(ha_vad_init(&g_vad, &cfg), "6.4 re-init valid config succeeds");
    }

    memset(silence, 0, sizeof(silence));
    for (i = 0; i < FRAME_LEN; ++i) {
        dc[i] = 16000;
        nyquist[i] = (i & 1u) ? -16000 : 16000;
    }

    /* Leading silence */
    res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
    check(res.flags == HA_VAD_NONE && !res.frame_voiced && res.rms == 0.0f,
          "6.5 silence produces HA_VAD_NONE and rms=0");

    /* DC offset rejected by zcr_min */
    res = ha_vad_process_frame(&g_vad, dc, FRAME_LEN);
    check(!res.frame_voiced && res.flags == HA_VAD_NONE,
          "6.6 high-energy DC offset rejected by zcr_min");

    /* High-freq Nyquist square wave rejected by zcr_max */
    res = ha_vad_process_frame(&g_vad, nyquist, FRAME_LEN);
    check(!res.frame_voiced && res.flags == HA_VAD_NONE && res.zcr > 0.9f,
          "6.7 Nyquist hiss (ZCR=1.0) rejected by zcr_max");

    ha_vad_reset(&g_vad);

    /* Attack frame 1 (voiced, not yet started) */
    fill_sine(speech, FRAME_LEN, 440.0, 12000.0, offset);
    offset += FRAME_LEN;
    res = ha_vad_process_frame(&g_vad, speech, FRAME_LEN);
    check(res.frame_voiced && res.flags == HA_VAD_NONE,
          "6.8 attack frame 1/2 voiced without premature start");

    /* Attack frame 2 -> SPEECH_START | SPEECH_ACTIVE */
    fill_sine(speech, FRAME_LEN, 440.0, 12000.0, offset);
    offset += FRAME_LEN;
    res = ha_vad_process_frame(&g_vad, speech, FRAME_LEN);
    check((res.flags & HA_VAD_SPEECH_START) != 0 &&
          (res.flags & HA_VAD_SPEECH_ACTIVE) != 0,
          "6.9 attack frame 2/2 emits SPEECH_START | SPEECH_ACTIVE");

    /* Hangover frames 1 & 2 stay active, then speech resumes resetting hangover */
    res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
    ok = (res.flags == HA_VAD_SPEECH_ACTIVE && !res.frame_voiced);
    res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
    ok = ok && (res.flags == HA_VAD_SPEECH_ACTIVE);
    check(ok, "6.10 brief silence (2/3) stays active during hangover");

    fill_sine(speech, FRAME_LEN, 440.0, 12000.0, offset);
    res = ha_vad_process_frame(&g_vad, speech, FRAME_LEN);
    check(res.flags == HA_VAD_SPEECH_ACTIVE && g_vad.hangover_count == 0,
          "6.11 resumed speech resets hangover counter");

    /* 3 unvoiced hangover frames held active, 4th emits SPEECH_END */
    ok = true;
    for (i = 0; i < 3; ++i) {
        res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
        if (res.flags != HA_VAD_SPEECH_ACTIVE) ok = false;
    }
    check(ok, "6.12 full 3-frame hangover stays SPEECH_ACTIVE");

    res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
    check(res.flags == HA_VAD_SPEECH_END,
          "6.13 4th unvoiced frame emits HA_VAD_SPEECH_END");

    res = ha_vad_process_frame(&g_vad, silence, FRAME_LEN);
    check(res.flags == HA_VAD_NONE,
          "6.14 subsequent silence returns HA_VAD_NONE");

    /* INT16_MIN overflow safety check */
    ha_vad_reset(&g_vad);
    res = ha_vad_process_frame(&g_vad, min_val, 1);
    check(res.rms > 0.99f && res.rms <= 1.0001f,
          "6.15 INT16_MIN sample yields normalized RMS ~1.0 safely");
}

/* ------------------------------------------------------------------------- */
/* 7. Memory footprint << 1 MB                                               */
/* ------------------------------------------------------------------------- */
static void test_07_memory_footprint(void)
{
    size_t static_total = sizeof(g_ring_1s) + sizeof(g_input) +
                          sizeof(g_hooks) + sizeof(g_vad);
    size_t ram = sg_get_process_ram_bytes();

    printf("\n== Group 7: Static footprint & RAM check ==\n");
    printf("      NOTE: sizeof(ha_input_state_t)  = %llu B\n",
           (unsigned long long)sizeof(ha_input_state_t));
    printf("      NOTE: sizeof(ha_hooks_handle_t) = %llu B\n",
           (unsigned long long)sizeof(ha_hooks_handle_t));
    printf("      NOTE: sizeof(ha_pcm_ring_t)     = %llu B\n",
           (unsigned long long)sizeof(ha_pcm_ring_t));
    printf("      NOTE: sizeof(ha_pcm_ring_1s_t)  = %llu B\n",
           (unsigned long long)sizeof(ha_pcm_ring_1s_t));
    printf("      NOTE: sizeof(ha_vad_state_t)    = %llu B\n",
           (unsigned long long)sizeof(ha_vad_state_t));
    printf("      NOTE: total static module bytes = %llu B (%.2f KB)\n",
           (unsigned long long)static_total, (double)static_total / 1024.0);
    printf("      NOTE: process working set RAM   = %llu B (%.2f MB)\n",
           (unsigned long long)ram, (double)ram / (1024.0 * 1024.0));

    check(static_total < 64u * 1024u, "7.1 total static footprint < 64 KB (<< 1 MB)");
    check(ram > 0 && ram < (size_t)SKYDIVE_MAX_RAM_BYTES,
          "7.2 process RAM < 100 MB ceiling");
}

int main(void)
{
    printf("Skydive-OS hooks_audio deterministic tests (7 groups)\n");
    test_01_injected_ignored();
    test_02_physical_preempt();
    test_03_ptt_transitions();
    test_04_double_escape();
    test_05_pcm_ring();
    test_06_vad();
    test_07_memory_footprint();

    printf("\n=== SUMMARY: %d tests, %d passed, %d failed (7/7 groups covered) ===\n",
           g_total, g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
