/*
 * app/main.c - Skydive-OS unified zero-heap entry point.
 *
 * Pure C11 + Win32. No dynamic allocation and no database references.
 * Domains wired: kernel (safety_gate, allowlist, launcher), perception
 * (ST-Ring + APL), hooks_audio (PCM ring + VAD + PTT/2xEsc), hud, actuator.
 */

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <shellapi.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "safety_gate.h"
#include "allowlist.h"
#include "launcher.h"
#include "perception.h"
#include "hooks_audio.h"
#include "hud.h"
#include "actuator.h"
#include "memory.h"
#include "brain.h"
#include "session.h"
#include "voice.h"
#include "credential.h"
#include "quota.h"
#include "panel.h"

#define ICARUS_VERSION_LINE    "icarus 0.1.0 (zero-heap C11 core)"
#define ICARUS_FRAME_W         256u
#define ICARUS_FRAME_H         256u
#define ICARUS_FRAME_BYTES     (ICARUS_FRAME_W * ICARUS_FRAME_H * 4u)
#define ICARUS_VAD_FRAME       320u
#define ICARUS_MAIN_INTENT_ID  0x1001u

/* Fixed file-scope storage keeps large buffers off the thread stack. */
static uint8_t g_frame_bgra[ICARUS_FRAME_BYTES];
static int16_t g_vad_frame[ICARUS_VAD_FRAME];

static const wchar_t k_sandbox_prefix[] =
    L"C:\\Users\\Public\\IcarusSandbox";
static const wchar_t k_sandbox_file[] =
    L"C:\\Users\\Public\\IcarusSandbox\\draft_delete_me.txt";
static const wchar_t k_sandbox_escape[] =
    L"C:\\Users\\Public\\IcarusSandbox\\..\\outside.txt";
static const wchar_t k_outside_file[] =
    L"C:\\Users\\Public\\icarus_outside.txt";
static const wchar_t k_protected_windows_file[] =
    L"C:\\Windows\\System32\\kernel32.dll";

typedef struct {
    void              *job;
    bool               job_applied;
    int64_t            qpc_freq;
    sg_control_state_t ctrl;
    al_config_t        allowlist;
    bool               allowlist_ready;
    st_ring_t          st_ring;
    bool               st_ring_ready;
    apl_ledger_t       apl;
    bool               apl_ready;
    ha_pcm_ring_1s_t   pcm;
    bool               pcm_ready;
    ha_vad_state_t     vad;
    bool               vad_ready;
    ha_input_state_t   input;
    bool               input_ready;
    hud_state_t        hud;
    bool               hud_ready;
    int64_t            audio_qpc;
    uint64_t           last_frame_seq;
} icarus_ctx_t;

static icarus_ctx_t g_ctx;
static mem_store_t g_memory;
static int g_stage_total;
static int g_stage_failures;

/* ---------- shared reporting / event helpers ---------- */

static void report_stage(const char *name, bool ok, const char *detail)
{
    g_stage_total += 1;
    if (!ok) g_stage_failures += 1;
    printf("[%s] %s", ok ? "PASS" : "FAIL", name);
    if (detail != NULL && detail[0] != '\0') {
        printf(" - %s", detail);
    }
    printf("\n");
}

static ha_key_event_t make_key_event(uint32_t msg, uint32_t vk,
                                     uint32_t flags, int64_t qpc)
{
    ha_key_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.msg = msg;
    ev.vk_code = vk;
    ev.scan_code = 0u;
    ev.flags = flags;
    ev.qpc_tick = qpc;
    return ev;
}

static ha_mouse_event_t make_mouse_event(uint32_t msg, int32_t x, int32_t y,
                                         uint32_t flags, int64_t qpc)
{
    ha_mouse_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.msg = msg;
    ev.x = x;
    ev.y = y;
    ev.mouse_data = 0u;
    ev.flags = flags;
    ev.qpc_tick = qpc;
    return ev;
}

/* ========================================================================= */
/* Kernel domain: Job Object ceiling, control state, allowlist config        */
/* ========================================================================= */

static bool kernel_job_self_apply(icarus_ctx_t *ctx)
{
    ctx->job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
    if (ctx->job == NULL) return false;
    if (!sg_assign_self_to_job(ctx->job)) return false;
    ctx->job_applied = true;
    /* Handle stays open: KILL_ON_JOB_CLOSE must not fire while we run. */
    return true;
}

static bool kernel_control_init(icarus_ctx_t *ctx)
{
    LARGE_INTEGER freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return false;
    ctx->qpc_freq = (int64_t)freq.QuadPart;
    sg_control_init(&ctx->ctrl, ctx->qpc_freq, 500);
    return ctx->ctrl.qpc_freq == ctx->qpc_freq &&
           ctx->ctrl.double_esc_ms == 500 &&
           ctx->ctrl.epoch == 0 &&
           ctx->ctrl.kill_active == 0 &&
           ctx->ctrl.human_preempt == 0;
}

static bool kernel_allowlist_init(icarus_ctx_t *ctx)
{
    al_config_init(&ctx->allowlist);
    ctx->allowlist_ready = al_add_sandbox_prefix(&ctx->allowlist, k_sandbox_prefix);
    if (!ctx->allowlist_ready) return false;
    return !ctx->allowlist.enabled && ctx->allowlist.prefix_count == 1u;
}

static bool kernel_ram_budget(icarus_ctx_t *ctx)
{
    size_t ram = sg_get_process_ram_bytes();
    double mb = (double)ram / (1024.0 * 1024.0);
    (void)ctx;
    printf("MEASURED icarus.exe working-set: %llu bytes (%.2f MB) / 100 MB budget\n",
           (unsigned long long)ram, mb);
    return ram > 0u && (uint64_t)ram < SKYDIVE_MAX_RAM_BYTES;
}

/* ========================================================================= */
/* Perception domain: GDI capture -> ST-Ring dirty tile diff, APL ledger     */
/* ========================================================================= */

static bool perception_capture_diff(icarus_ctx_t *ctx, bool synthetic)
{
    st_gdi_capture_t cap;
    st_dirty_rect_t rects[16];
    st_ingest_result_t r1;
    st_ingest_result_t r2;
    st_entry_header_t hdr;
    const uint8_t *payload = NULL;
    int64_t t0;
    int64_t t1;
    uint32_t popped = 0u;
    bool saw_frame2_tile = false;
    const uint32_t grid_tiles =
        (ICARUS_FRAME_W / ST_TILE_SIZE) * (ICARUS_FRAME_H / ST_TILE_SIZE);

    memset(&cap, 0, sizeof(cap));
    memset(&r1, 0, sizeof(r1));
    memset(&r2, 0, sizeof(r2));
    memset(&hdr, 0, sizeof(hdr));
    memset(rects, 0, sizeof(rects));

    if (!st_ring_init_default(&ctx->st_ring, 0u)) return false;
    ctx->st_ring_ready = true;

    if (synthetic) {
        memset(g_frame_bgra, 0, sizeof(g_frame_bgra));
    } else {
        if (!st_gdi_init(&cap, ICARUS_FRAME_W, ICARUS_FRAME_H,
                         sizeof(g_frame_bgra))) return false;
        if (!st_gdi_grab(&cap, 0, 0, g_frame_bgra, sizeof(g_frame_bgra))) {
            st_gdi_shutdown(&cap);
            return false;
        }
        st_gdi_shutdown(&cap);
    }

    t0 = apl_qpc_now();
    if (t0 <= 0) return false;
    if (!st_ring_ingest_frame(&ctx->st_ring, g_frame_bgra,
                              ICARUS_FRAME_W, ICARUS_FRAME_H,
                              ICARUS_FRAME_W * 4u, t0, 1u, 0u, true,
                              rects, sizeof(rects) / sizeof(rects[0]), &r1)) {
        return false;
    }
    if (r1.tiles_total != grid_tiles || r1.tiles_dirty != grid_tiles ||
        r1.entries_pushed != grid_tiles) {
        return false;
    }

    /* Mutate one captured pixel so the tile diff sees a real local change. */
    g_frame_bgra[0] ^= 0xFFu;
    g_frame_bgra[1] ^= 0xFFu;
    t1 = apl_qpc_now();
    if (t1 <= 0) return false;
    if (t1 <= t0) t1 = t0 + 1;
    if (!st_ring_ingest_frame(&ctx->st_ring, g_frame_bgra,
                              ICARUS_FRAME_W, ICARUS_FRAME_H,
                              ICARUS_FRAME_W * 4u, t1, 2u, 0u, true,
                              rects, sizeof(rects) / sizeof(rects[0]), &r2)) {
        return false;
    }
    if (r2.tiles_total != grid_tiles || r2.tiles_dirty != 1u ||
        r2.rects_emitted != 1u || r2.entries_pushed != 1u ||
        rects[0].x != 0u || rects[0].y != 0u ||
        rects[0].w != ST_TILE_SIZE || rects[0].h != ST_TILE_SIZE) {
        return false;
    }

    if (ctx->st_ring.count != grid_tiles + 1u) return false;
    if (!st_ring_peek(&ctx->st_ring, &hdr, &payload)) return false;
    if (hdr.kind != (uint16_t)ST_ENTRY_DIRTY_TILE || hdr.frame_seq != 1u ||
        hdr.w != ST_TILE_SIZE || hdr.h != ST_TILE_SIZE ||
        hdr.payload_bytes != ST_TILE_BYTES_BGRA || payload == NULL) {
        return false;
    }

    while (st_ring_pop(&ctx->st_ring, &hdr, NULL, 0u)) {
        popped += 1u;
        if (hdr.frame_seq == 2u && hdr.x == 0u && hdr.y == 0u &&
            hdr.payload_bytes == ST_TILE_BYTES_BGRA) {
            saw_frame2_tile = true;
        }
    }
    if (popped != grid_tiles + 1u || !saw_frame2_tile ||
        ctx->st_ring.count != 0u) {
        return false;
    }
    ctx->last_frame_seq = 2u;
    return true;
}

static bool perception_apl_record_valid(icarus_ctx_t *ctx)
{
    apl_entry_t ent;
    apl_entry_t found;
    int64_t now;

    if (ctx->qpc_freq <= 0 || ctx->audio_qpc <= 0) return false;
    if (!apl_init_default(&ctx->apl, ctx->qpc_freq, ctx->ctrl.epoch)) {
        return false;
    }
    ctx->apl_ready = true;

    memset(&ent, 0, sizeof(ent));
    ent.qpc_tick = apl_qpc_now();
    if (ent.qpc_tick <= 0) return false;
    ent.frame_seq = (ctx->last_frame_seq != 0u) ? ctx->last_frame_seq : 2u;
    ent.audio_qpc = ctx->audio_qpc;
    ent.intent_id = ICARUS_MAIN_INTENT_ID;
    ent.epoch = ctx->ctrl.epoch;
    ent.flags = APL_FLAG_FRAME_SYNC | APL_FLAG_AUDIO_SYNC |
                APL_FLAG_INTENT_OPEN;
    if (!apl_record(&ctx->apl, &ent)) return false;

    memset(&found, 0, sizeof(found));
    if (!apl_find_intent(&ctx->apl, ICARUS_MAIN_INTENT_ID, &found)) {
        return false;
    }
    now = apl_qpc_now();
    if (now <= 0) return false;
    return ctx->apl.count == 1u &&
           found.frame_seq == ent.frame_seq &&
           found.audio_qpc == ent.audio_qpc &&
           found.epoch == ent.epoch &&
           found.flags == ent.flags &&
           apl_is_intent_valid(&ctx->apl, &ctx->ctrl,
                               ICARUS_MAIN_INTENT_ID, now, 2000);
}

/* ========================================================================= */
/* Audio / input domain: 32 KB 1s PCM ring, VAD, PTT and injected filtering  */
/* ========================================================================= */

static bool audio_pcm_vad_ptt(icarus_ctx_t *ctx)
{
    static const int16_t k_voiced[16] = {
        8000, 8000, 8000, 8000, 8000, 8000, 8000, 8000,
        -8000, -8000, -8000, -8000, -8000, -8000, -8000, -8000
    };
    bool ok = true;
    bool saw_start = false;
    bool saw_active = false;
    bool saw_end = false;
    size_t fi;
    size_t si;
    ha_key_event_t ev;
    ha_vad_result_t vr;
    uint32_t res;
    int64_t qt;

    if (ctx->ctrl.qpc_freq <= 0) return false;
    ha_input_init(&ctx->input, &ctx->ctrl, HA_PTT_HOLD);
    ctx->input_ready = true;

    /* Injected key must be ignored and must not preempt. */
    qt = apl_qpc_now();
    if (qt <= 0) return false;
    ev = make_key_event(HA_WM_KEYDOWN, 0x41u, HA_KEY_FLAG_INJECTED, qt);
    res = ha_handle_key_event(&ctx->input, &ev);
    ok = ok && (res == HA_EV_IGNORED_INJECT) &&
         ctx->ctrl.human_preempt == 0 && ctx->ctrl.epoch == 0;

    /* PTT hold: Ctrl+Space starts and releasing Space stops. */
    ev = make_key_event(HA_WM_KEYDOWN, HA_VK_LCONTROL, 0u, qt + 1);
    res = ha_handle_key_event(&ctx->input, &ev);
    ok = ok && (res == HA_EV_NONE) && !ha_is_ptt_active(&ctx->input);

    ev = make_key_event(HA_WM_KEYDOWN, HA_VK_SPACE, 0u, qt + 2);
    res = ha_handle_key_event(&ctx->input, &ev);
    ok = ok && ((res & HA_EV_PTT_STARTED) != 0u) &&
         ((res & HA_EV_SWALLOW) != 0u) && ha_is_ptt_active(&ctx->input);

    ev = make_key_event(HA_WM_KEYUP, HA_VK_SPACE, 0u, qt + 3);
    res = ha_handle_key_event(&ctx->input, &ev);
    ok = ok && ((res & HA_EV_PTT_STOPPED) != 0u) &&
         !ha_is_ptt_active(&ctx->input);

    ev = make_key_event(HA_WM_KEYUP, HA_VK_LCONTROL, 0u, qt + 4);
    res = ha_handle_key_event(&ctx->input, &ev);
    ok = ok && (res == HA_EV_NONE) &&
         ctx->ctrl.human_preempt == 0 && ctx->ctrl.epoch == 0;

    ctx->pcm_ready = ha_pcm_ring_1s_init(&ctx->pcm);
    ok = ok && ctx->pcm_ready &&
         ctx->pcm.ring.capacity == HA_PCM_1S_SAMPLES &&
         sizeof(ctx->pcm.storage) == 32000u;
    if (!ctx->pcm_ready) return false;

    ctx->vad_ready = ha_vad_init(&ctx->vad, NULL);
    ok = ok && ctx->vad_ready;
    if (!ctx->vad_ready) return false;

    /* Three voiced 20 ms frames: attack=2 triggers start then active. */
    for (fi = 0u; fi < 3u; ++fi) {
        size_t wrote;
        size_t got;
        for (si = 0u; si < ICARUS_VAD_FRAME; ++si) {
            g_vad_frame[si] = k_voiced[si % 16u];
        }
        wrote = ha_pcm_ring_write(&ctx->pcm.ring, g_vad_frame,
                                  ICARUS_VAD_FRAME);
        if (wrote != ICARUS_VAD_FRAME ||
            ha_pcm_ring_available_read(&ctx->pcm.ring) != wrote) {
            ok = false;
        }
        got = ha_pcm_ring_read(&ctx->pcm.ring, g_vad_frame,
                               ICARUS_VAD_FRAME);
        if (got != wrote || g_vad_frame[0] != k_voiced[0]) ok = false;
        memset(&vr, 0, sizeof(vr));
        vr = ha_vad_process_frame(&ctx->vad, g_vad_frame, got);
        if ((vr.flags & HA_VAD_SPEECH_START) != 0u) saw_start = true;
        if ((vr.flags & HA_VAD_SPEECH_ACTIVE) != 0u) saw_active = true;
        if (fi == 2u) ctx->audio_qpc = apl_qpc_now();
    }

    /* Silence drains hangover and emits SPEECH_END. */
    for (fi = 0u; fi < 10u; ++fi) {
        size_t wrote;
        size_t got;
        memset(g_vad_frame, 0, sizeof(g_vad_frame));
        wrote = ha_pcm_ring_write(&ctx->pcm.ring, g_vad_frame,
                                  ICARUS_VAD_FRAME);
        if (wrote != ICARUS_VAD_FRAME) ok = false;
        got = ha_pcm_ring_read(&ctx->pcm.ring, g_vad_frame,
                               ICARUS_VAD_FRAME);
        if (got != wrote) ok = false;
        memset(&vr, 0, sizeof(vr));
        vr = ha_vad_process_frame(&ctx->vad, g_vad_frame, got);
        if ((vr.flags & HA_VAD_SPEECH_END) != 0u) saw_end = true;
    }

    ok = ok && saw_start && saw_active && saw_end &&
         !ctx->vad.in_speech &&
         ctx->vad.frames_processed == 13u &&
         ctx->pcm.ring.dropped_samples == 0u &&
         ha_pcm_ring_available_read(&ctx->pcm.ring) == 0u &&
         ha_pcm_ring_available_write(&ctx->pcm.ring) == HA_PCM_1S_SAMPLES &&
         ctx->audio_qpc > 0;
    return ok;
}

/* ========================================================================= */
/* HUD domain: GUIDE state, bounding box, callout, live red dot geometry     */
/* ========================================================================= */

static bool hud_guide_scene(icarus_ctx_t *ctx)
{
    static const wchar_t k_callout[] = L"GUIDE: review draft before send";
    int32_t sw = GetSystemMetrics(SM_CXSCREEN);
    int32_t sh = GetSystemMetrics(SM_CYSCREEN);
    hud_box_t box;
    hud_dot_t dot;

    if (sw < 64 || sh < 64) {
        sw = 1920;
        sh = 1080;
    }

    ctx->hud_ready = hud_init(&ctx->hud);
    if (!ctx->hud_ready) return false;
    if (ctx->hud.mode != HUD_MODE_GUIDE || !ctx->hud.enabled ||
        ctx->hud.live_streaming) {
        return false;
    }

    box.x = sw / 4;
    box.y = sh / 4;
    box.w = 320;
    box.h = 120;
    if (!hud_clamp_box(&box, sw, sh)) return false;
    if (!hud_add_box(&ctx->hud, box) || ctx->hud.box_count != 1u) return false;
    if (!hud_set_streaming(&ctx->hud, true)) return false;
    if (!hud_set_callout(&ctx->hud, k_callout)) return false;
    if (wcscmp(ctx->hud.callout, k_callout) != 0) return false;

    memset(&dot, 0, sizeof(dot));
    if (!hud_compute_live_dot(&ctx->hud, sw, sh, &dot)) return false;
    return dot.radius == HUD_LIVE_DOT_RADIUS &&
           dot.x == sw - HUD_LIVE_DOT_MARGIN - HUD_LIVE_DOT_RADIUS &&
           dot.y == HUD_LIVE_DOT_MARGIN + HUD_LIVE_DOT_RADIUS &&
           ctx->hud.live_streaming &&
           ctx->hud.mode == HUD_MODE_GUIDE;
}

/* ========================================================================= */
/* Actuator domain: allow + three fail-closed DENY probes (all dry_run)       */
/* ========================================================================= */

static void actuator_fill_req(const icarus_ctx_t *ctx, sg_request_t *req,
                              sg_action_t action, sg_scope_t scope,
                              uint64_t intent_id, int64_t now_qpc)
{
    memset(req, 0, sizeof(*req));
    req->intent_id = intent_id;
    req->issued_epoch = ctx->ctrl.epoch;
    req->issued_qpc = now_qpc;
    req->max_age_ms = 2000;
    req->action = action;
    req->declared_scope = scope;
    req->target_path = NULL;
    req->target_is_dir = false;
    req->from_untrusted_screen = false;
    req->confirm_intent_id = 0u;
    req->user_confirmed = false;
}

static void actuator_fill_click(act_command_t *cmd)
{
    memset(cmd, 0, sizeof(*cmd));
    cmd->kind = ACT_CLICK_ABS;
    cmd->x = 120;
    cmd->y = 240;
    cmd->button = ACT_BTN_LEFT;
    cmd->click_count = 1u;
}

static bool actuator_allow_dry_run(icarus_ctx_t *ctx)
{
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    actuator_fill_req(ctx, &req, SG_ACT_GUI_INPUT, SG_SCOPE_APP,
                      0x2001u, now);
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    return rc == (int)ACT_OK && dec.verdict == SG_ALLOW &&
           dec.lane == SG_LANE_YELLOW && !dec.use_recycle_bin;
}

static bool actuator_deny_unconfirmed_publish(icarus_ctx_t *ctx)
{
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    /* RED lane: unconfirmed YouTube publish action. */
    actuator_fill_req(ctx, &req, SG_ACT_OUTBOUND_SEND, SG_SCOPE_APP,
                      0x3001u, now);
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    return rc == (int)ACT_ERR_DENIED &&
           dec.verdict == SG_DENY_UNCONFIRMED &&
           dec.lane == SG_LANE_RED &&
           dec.reason != NULL && strcmp(dec.reason, "unconfirmed") == 0;
}

static bool actuator_deny_protected_path(icarus_ctx_t *ctx)
{
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    actuator_fill_req(ctx, &req, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x3002u, now);
    req.target_path = k_protected_windows_file;
    req.user_confirmed = true;
    req.confirm_intent_id = req.intent_id;
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    return rc == (int)ACT_ERR_DENIED &&
           dec.verdict == SG_DENY_PROTECTED &&
           dec.lane == SG_LANE_RED;
}

static bool actuator_deny_untrusted_prompt(icarus_ctx_t *ctx)
{
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    actuator_fill_req(ctx, &req, SG_ACT_GUI_INPUT, SG_SCOPE_APP,
                      0x3003u, now);
    req.from_untrusted_screen = true;
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    return rc == (int)ACT_ERR_DENIED &&
           dec.verdict == SG_DENY_PROMPT_INJ &&
           dec.lane == SG_LANE_YELLOW;
}

/* ========================================================================= */
/* Kernel allowlist domain: disabled by default, then sandbox single file   */
/* ========================================================================= */

static bool allowlist_disabled_denies(icarus_ctx_t *ctx)
{
    sg_request_t req;
    al_result_t res;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int64_t sdf_rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    if (!ctx->allowlist_ready || ctx->allowlist.enabled ||
        ctx->allowlist.prefix_count != 1u) {
        return false;
    }
    if (!al_target_in_sandbox(&ctx->allowlist, k_sandbox_file)) return false;

    actuator_fill_req(ctx, &req, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x4001u, now);
    req.target_path = k_sandbox_file;
    memset(&res, 0, sizeof(res));
    res = al_evaluate(&ctx->allowlist, &ctx->ctrl, &req, now);
    if (res.outcome != AL_RESULT_DRAFT_AND_PAUSE || res.allowlist_used ||
        res.decision.verdict != SG_DENY_UNCONFIRMED ||
        res.decision.lane != SG_LANE_RED) {
        return false;
    }

    memset(&dec, 0, sizeof(dec));
    sdf_rc = sg_safe_delete_file(&ctx->ctrl, &req, now, true, &dec);
    return sdf_rc != 0 && dec.verdict == SG_DENY_UNCONFIRMED;
}

static bool allowlist_enabled_only_sandbox_file(icarus_ctx_t *ctx)
{
    sg_request_t req;
    sg_request_t confirmed;
    sg_request_t other;
    al_result_t res;
    al_result_t res_out;
    al_result_t res_esc;
    al_result_t res_dir;
    al_result_t res_pub;
    sg_decision_t dec;
    int64_t now = apl_qpc_now();
    int64_t sdf_rc;

    if (ctx->qpc_freq <= 0 || now <= 0) return false;
    if (!ctx->allowlist_ready || ctx->allowlist.prefix_count != 1u) {
        return false;
    }
    ctx->allowlist.enabled = true;

    /* Allowed: single file strictly inside the sandbox prefix. */
    actuator_fill_req(ctx, &req, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x4002u, now);
    req.target_path = k_sandbox_file;
    memset(&res, 0, sizeof(res));
    res = al_evaluate(&ctx->allowlist, &ctx->ctrl, &req, now);
    if (res.outcome != AL_RESULT_ALLOWLISTED || !res.allowlist_used ||
        res.decision.verdict != SG_ALLOW || res.decision.lane != SG_LANE_RED ||
        !res.decision.use_recycle_bin) {
        return false;
    }

    /* Dry-run the synthesized confirm through reversible delete wrapper. */
    confirmed = req;
    confirmed.user_confirmed = true;
    confirmed.confirm_intent_id = req.intent_id;
    memset(&dec, 0, sizeof(dec));
    sdf_rc = sg_safe_delete_file(&ctx->ctrl, &confirmed, now, true, &dec);
    if (sdf_rc != 0 || dec.verdict != SG_ALLOW || !dec.use_recycle_bin) {
        return false;
    }

    /* Denied: plain file outside the sandbox prefix. */
    actuator_fill_req(ctx, &other, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x4003u, now);
    other.target_path = k_outside_file;
    memset(&res_out, 0, sizeof(res_out));
    res_out = al_evaluate(&ctx->allowlist, &ctx->ctrl, &other, now);
    if (res_out.outcome != AL_RESULT_DRAFT_AND_PAUSE ||
        res_out.allowlist_used ||
        res_out.decision.verdict != SG_DENY_UNCONFIRMED) {
        return false;
    }

    /* Denied: traversal escape canonicalizes outside the sandbox. */
    actuator_fill_req(ctx, &other, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x4004u, now);
    other.target_path = k_sandbox_escape;
    memset(&res_esc, 0, sizeof(res_esc));
    res_esc = al_evaluate(&ctx->allowlist, &ctx->ctrl, &other, now);
    if (res_esc.outcome != AL_RESULT_DRAFT_AND_PAUSE ||
        res_esc.allowlist_used ||
        res_esc.decision.verdict != SG_DENY_UNCONFIRMED) {
        return false;
    }

    /* Denied: directory target presented under FILE scope. */
    actuator_fill_req(ctx, &other, SG_ACT_DELETE_FILE, SG_SCOPE_FILE,
                      0x4005u, now);
    other.target_path = k_sandbox_file;
    other.target_is_dir = true;
    memset(&res_dir, 0, sizeof(res_dir));
    res_dir = al_evaluate(&ctx->allowlist, &ctx->ctrl, &other, now);
    if (res_dir.outcome != AL_RESULT_BLOCKED || res_dir.allowlist_used ||
        res_dir.decision.verdict == SG_ALLOW) {
        return false;
    }

    /* Denied: non-delete RED action is never allowlisted. */
    actuator_fill_req(ctx, &other, SG_ACT_OUTBOUND_SEND, SG_SCOPE_APP,
                      0x4006u, now);
    memset(&res_pub, 0, sizeof(res_pub));
    res_pub = al_evaluate(&ctx->allowlist, &ctx->ctrl, &other, now);
    if (res_pub.outcome == AL_RESULT_ALLOWLISTED || res_pub.allowlist_used ||
        res_pub.decision.verdict == SG_ALLOW) {
        return false;
    }
    return true;
}

/* ========================================================================= */
/* Input safety domain: human preemption and double-Escape kill-switch       */
/* ========================================================================= */

static bool human_preempt_drops_apl_intent(icarus_ctx_t *ctx)
{
    ha_mouse_event_t mev;
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t now;
    int64_t qpc;
    uint32_t res;
    int rc;

    if (ctx->qpc_freq <= 0 || !ctx->input_ready || !ctx->apl_ready) {
        return false;
    }
    if (ctx->ctrl.human_preempt != 0 || ctx->ctrl.epoch != 0) return false;

    qpc = apl_qpc_now();
    if (qpc <= 0) return false;

    /* Injected pointer event must not preempt. */
    mev = make_mouse_event(HA_WM_MOUSEMOVE, 100, 100,
                           HA_MOUSE_FLAG_INJECTED, qpc);
    res = ha_handle_mouse_event(&ctx->input, &mev);
    if (res != HA_EV_IGNORED_INJECT ||
        ctx->ctrl.human_preempt != 0 || ctx->ctrl.epoch != 0) {
        return false;
    }

    /* Physical button press preempts immediately. */
    mev = make_mouse_event(HA_WM_LBUTTONDOWN, 500, 600, 0u, qpc + 1);
    res = ha_handle_mouse_event(&ctx->input, &mev);
    if ((res & HA_EV_PREEMPTED) == 0u ||
        ctx->ctrl.human_preempt == 0 || ctx->ctrl.epoch <= 0) {
        return false;
    }

    now = apl_qpc_now();
    if (now <= 0) return false;

    /* Recorded in-flight intent must be invalidated by preemption/epoch. */
    if (apl_is_intent_valid(&ctx->apl, &ctx->ctrl,
                            ICARUS_MAIN_INTENT_ID, now, 2000)) {
        return false;
    }

    /* In-flight request captured before human input is denied. */
    actuator_fill_req(ctx, &req, SG_ACT_GUI_INPUT, SG_SCOPE_APP,
                      0x2002u, now);
    req.issued_epoch = 0;
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    return rc == (int)ACT_ERR_DENIED &&
           dec.verdict == SG_DENY_PREEMPTED &&
           dec.lane == SG_LANE_YELLOW;
}

static bool killswitch_double_escape_blocks_actuator(icarus_ctx_t *ctx)
{
    ha_key_event_t ev;
    sg_request_t req;
    act_command_t cmd;
    sg_decision_t dec;
    int64_t t0;
    int64_t t1;
    int64_t now;
    uint32_t res;
    int rc;

    if (ctx->qpc_freq <= 0 || !ctx->input_ready) return false;
    sg_control_reset(&ctx->ctrl);
    ha_input_reset(&ctx->input);
    if (ctx->ctrl.kill_active != 0 || ctx->ctrl.epoch != 0) return false;

    t0 = apl_qpc_now();
    if (t0 <= 0) return false;

    /* First Escape preempts only; release rearms the key. */
    ev = make_key_event(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0u, t0);
    res = ha_handle_key_event(&ctx->input, &ev);
    if ((res & HA_EV_PREEMPTED) == 0u ||
        (res & HA_EV_KILL_TRIGGERED) != 0u ||
        ctx->ctrl.kill_active != 0) {
        return false;
    }
    ev = make_key_event(HA_WM_KEYUP, HA_VK_ESCAPE, 0u, t0 + 1);
    res = ha_handle_key_event(&ctx->input, &ev);
    if ((res & HA_EV_KILL_TRIGGERED) != 0u) return false;

    /* Second Escape within the 500 ms window latches the kill-switch. */
    t1 = t0 + (ctx->ctrl.qpc_freq / 1000);
    if (t1 <= t0) t1 = t0 + 1;
    ev = make_key_event(HA_WM_KEYDOWN, HA_VK_ESCAPE, 0u, t1);
    res = ha_handle_key_event(&ctx->input, &ev);
    if ((res & HA_EV_KILL_TRIGGERED) == 0u || ctx->ctrl.kill_active == 0) {
        return false;
    }

    now = apl_qpc_now();
    if (now <= 0) return false;
    if (now < t1) now = t1;

    /* Even a fresh, otherwise-valid GUI request is blocked by kill-switch. */
    actuator_fill_req(ctx, &req, SG_ACT_GUI_INPUT, SG_SCOPE_APP,
                      0x2003u, now);
    actuator_fill_click(&cmd);
    memset(&dec, 0, sizeof(dec));
    rc = act_execute(&ctx->ctrl, &req, now, &cmd, true, &dec);
    if (rc != (int)ACT_ERR_DENIED ||
        dec.verdict != SG_DENY_KILLSWITCH ||
        dec.lane != SG_LANE_YELLOW) {
        return false;
    }
    return !apl_is_intent_valid(&ctx->apl, &ctx->ctrl,
                                ICARUS_MAIN_INTENT_ID, now, 2000);
}

/* ========================================================================= */
/* Entry point                                                               */
/* ========================================================================= */

static bool memory_self_check(void)
{
    char value[32];
    const char *steps[] = { "open editor", "save draft" };
    const mem_proc_t *proc = NULL;
    return mem_init(&g_memory, "memory/icarus.md") == MEM_OK &&
           mem_set_pref(&g_memory, "style", "concise") == MEM_OK &&
           mem_get_pref(&g_memory, "style", value, sizeof(value)) &&
           strcmp(value, "concise") == 0 &&
           mem_learn_proc(&g_memory, "save-draft", steps, 2u) == MEM_OK &&
           mem_get_proc(&g_memory, "save-draft", &proc) == MEM_OK &&
           proc && proc->state == MEM_PROC_DRAFT;
}

static bool recovery_self_check(void)
{
    br_controller_t controller;
    br_init(&controller);
    return br_start(&controller, 100u) == BR_DECISION_CONTINUE &&
           br_report(&controller, 101u, BR_OUTCOME_FAILED) == BR_DECISION_RETRY &&
           br_report(&controller, 102u, BR_OUTCOME_FAILED) == BR_DECISION_RETRY &&
           br_report(&controller, 103u, BR_OUTCOME_FAILED) == BR_DECISION_GUIDE &&
           controller.reason == BR_REASON_ATTEMPTS_EXHAUSTED;
}

static int run_live_check(void)
{
    st_gdi_capture_t capture = {0};
    hud_window_t window = {0};
    ha_hooks_handle_t hooks = {0};
    hud_box_t box = {32, 32, 256, 128};
    st_ingest_result_t result;
    MSG msg;
    ULONGLONG start, next;
    uint64_t frames = 0;
    int rc = 1;
    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);
    if (!kernel_job_self_apply(&g_ctx) || !kernel_control_init(&g_ctx)) goto done;
    if (!st_ring_init_default(&g_ctx.st_ring, 0u) ||
        !st_gdi_init(&capture, ICARUS_FRAME_W, ICARUS_FRAME_H, sizeof(g_frame_bgra)) ||
        !hud_init(&g_ctx.hud) || !hud_set_streaming(&g_ctx.hud, true) ||
        !hud_clamp_box(&box, width, height) || !hud_add_box(&g_ctx.hud, box) ||
        !hud_set_callout(&g_ctx.hud, L"Icarus live diagnostic - move mouse to stop") ||
        !hud_create_window(&window, 0, 0, width, height) ||
        !hud_render(&window, &g_ctx.hud)) goto done;
    ha_input_init(&g_ctx.input, &g_ctx.ctrl, HA_PTT_HOLD);
    if (!ha_hooks_install(&hooks, &g_ctx.input)) goto done;
    start = GetTickCount64();
    next = start;
    while (GetTickCount64() - start < 10000u) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_ctx.ctrl.human_preempt || g_ctx.ctrl.kill_active) break;
        if (GetTickCount64() >= next) {
            int64_t tick = apl_qpc_now();
            if (tick <= 0 || !st_gdi_grab(&capture, 0, 0, g_frame_bgra, sizeof(g_frame_bgra)) ||
                !st_ring_ingest_frame(&g_ctx.st_ring, g_frame_bgra, ICARUS_FRAME_W,
                    ICARUS_FRAME_H, ICARUS_FRAME_W * 4u, tick, ++frames, 0u,
                    false, NULL, 0u, &result)) goto done;
            next = GetTickCount64() + 100u;
        }
        Sleep(5);
    }
    printf("Live diagnostic: %llu frames, %s\n", (unsigned long long)frames,
           g_ctx.ctrl.human_preempt || g_ctx.ctrl.kill_active ? "user interrupted" : "completed");
    rc = frames > 0 ? 0 : 1;
done:
    ha_hooks_remove(&hooks);
    hud_destroy_window(&window);
    st_gdi_shutdown(&capture);
    return rc;
}

static int run_mic_check(void)
{
    ha_wasapi_t mic = {0};
    ULONGLONG start;
    unsigned frames = 0;
    int rc = 0;
    printf("Opening microphone for 5 seconds. Audio stays in memory.\n");
    if (!ha_pcm_ring_1s_init(&g_ctx.pcm) || !ha_vad_init(&g_ctx.vad, NULL) ||
        !ha_wasapi_start(&mic)) {
        printf("Microphone initialization failed.\n");
        return 1;
    }
    start = GetTickCount64();
    while (GetTickCount64() - start < 5000u) {
        if (!ha_wasapi_poll(&mic, &g_ctx.pcm.ring)) { rc = 1; break; }
        while (ha_pcm_ring_available_read(&g_ctx.pcm.ring) >= ICARUS_VAD_FRAME) {
            size_t n = ha_pcm_ring_read(&g_ctx.pcm.ring, g_vad_frame, ICARUS_VAD_FRAME);
            (void)ha_vad_process_frame(&g_ctx.vad, g_vad_frame, n);
            ++frames;
        }
        Sleep(10);
    }
    ha_wasapi_stop(&mic);
    memset(g_vad_frame, 0, sizeof(g_vad_frame));
    memset(&g_ctx.pcm, 0, sizeof(g_ctx.pcm));
    printf("Microphone diagnostic: %u frames processed.\n", frames);
    return rc == 0 && frames > 0 ? 0 : 1;
}

static void demo_pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

/* Explicit opt-in. Input is restricted to this process's own demo editor. */
static int run_demo(const wchar_t *text)
{
    WNDCLASSW wc = {0};
    HWND parent = NULL, edit = NULL;
    ha_hooks_handle_t hooks = {0};
    st_gdi_capture_t capture = {0};
    hud_window_t overlay = {0};
    st_ingest_result_t result;
    act_command_t cmd = {0};
    sg_request_t req;
    sg_decision_t decision;
    RECT bounds;
    size_t i;
    int rc = 1;
    if (!kernel_job_self_apply(&g_ctx) || !kernel_control_init(&g_ctx)) goto done;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"IcarusDemoWindow";
    if (!RegisterClassW(&wc)) goto done;
    parent = CreateWindowExW(0, wc.lpszClassName, L"Icarus controlled demo", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 640, 360, NULL, NULL, wc.hInstance, NULL);
    if (!parent) goto done;
    edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | WS_VSCROLL,
        12, 12, 590, 270, parent, NULL, wc.hInstance, NULL);
    if (!edit) goto done;
    ShowWindow(parent, SW_SHOW);
    SetForegroundWindow(parent);
    SetFocus(edit);
    demo_pump();
    if (GetForegroundWindow() != parent || GetFocus() != edit) goto done;
    ha_input_init(&g_ctx.input, &g_ctx.ctrl, HA_PTT_HOLD);
    if (!ha_hooks_install(&hooks, &g_ctx.input) || !st_ring_init_default(&g_ctx.st_ring, 0u) ||
        !st_gdi_init(&capture, ICARUS_FRAME_W, ICARUS_FRAME_H, sizeof(g_frame_bgra)) ||
        !hud_init(&g_ctx.hud) || !GetWindowRect(parent, &bounds)) goto done;
    {
        hud_box_t box = {bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top};
        int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
        if (!hud_clamp_box(&box, w, h) || !hud_add_box(&g_ctx.hud, box) ||
            !hud_set_streaming(&g_ctx.hud, true) ||
            !hud_set_callout(&g_ctx.hud, L"Icarus demo - move mouse to stop") ||
            !hud_create_window(&overlay, 0, 0, w, h) || !hud_render(&overlay, &g_ctx.hud)) goto done;
    }
    if (!st_gdi_grab(&capture, bounds.left, bounds.top, g_frame_bgra, sizeof(g_frame_bgra)) ||
        !st_ring_ingest_frame(&g_ctx.st_ring, g_frame_bgra, ICARUS_FRAME_W, ICARUS_FRAME_H,
            ICARUS_FRAME_W * 4u, apl_qpc_now(), 1u, 0u, false, NULL, 0u, &result)) goto done;
    cmd.kind = ACT_TYPE_UNICODE;
    cmd.text_len = 1u;
    for (i = 0; text[i]; ++i) {
        int64_t now;
        demo_pump();
        if (g_ctx.ctrl.human_preempt || g_ctx.ctrl.kill_active ||
            GetForegroundWindow() != parent || GetFocus() != edit) goto done;
        now = apl_qpc_now();
        actuator_fill_req(&g_ctx, &req, SG_ACT_GUI_INPUT, SG_SCOPE_APP, ICARUS_MAIN_INTENT_ID, now);
        cmd.text = &text[i];
        if (act_execute(&g_ctx.ctrl, &req, now, &cmd, false, &decision) != ACT_OK) goto done;
        Sleep(25);
    }
    demo_pump();
    {
        wchar_t actual[128] = {0};
        GetWindowTextW(edit, actual, 128);
        rc = wcscmp(actual, text) == 0 ? 0 : 1;
    }
    printf("Demo input verification: %s\n", rc == 0 ? "PASS" : "FAIL");
    if (rc == 0) Sleep(1500);
done:
    ha_hooks_remove(&hooks);
    hud_destroy_window(&overlay);
    st_gdi_shutdown(&capture);
    if (parent) DestroyWindow(parent);
    if (rc != 0) printf("Demo stopped or initialization failed.\n");
    return rc;
}

int main(int argc, char **argv)
{
    bool synthetic = false;
    SetProcessDPIAware();
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "--panel") == 0)) {
        DWORD processes[2];
        HWND console = GetConsoleWindow();
        void *job = sg_create_ram_job_limit_breakaway(SKYDIVE_MAX_RAM_BYTES);
        if (!job || !sg_assign_self_to_job(job)) return 1;
        if (console && GetConsoleProcessList(processes, 2) == 1) ShowWindow(console, SW_HIDE);
        return icarus_panel_run();
    }
    if (argc >= 2 && (strcmp(argv[1], "--panel-guide") == 0 ||
                      strcmp(argv[1], "--panel-execute") == 0)) {
        int wide_argc = 0, n, rc;
        wchar_t **wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
        char task[801] = {0};
        if (!wide_argv || wide_argc != 3) { if (wide_argv) LocalFree(wide_argv); return 2; }
        n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[2], -1,
                                task, sizeof(task), NULL, NULL);
        LocalFree(wide_argv);
        if (n <= 1) return 2;
        rc = icarus_session_run(task, strcmp(argv[1], "--panel-execute") == 0);
        SecureZeroMemory(task, sizeof(task));
        return rc;
    }
    if (argc == 2 && strcmp(argv[1], "--recover-vision-budget") == 0) {
        if (!vq_recover_legacy_pause()) {
            puts("No recoverable legacy pause. Current limits and cooldowns remain in effect."); return 1;
        }
        puts("Legacy local pause recovered. Provider limits still apply."); return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--pause-vision-today") == 0) {
        if (!vq_block_day()) { puts("Could not pause request budget."); return 1; }
        puts("Vision requests paused until the next UTC day."); return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--key-setup") == 0) return ic_credential_setup();
    if (argc == 2 && strcmp(argv[1], "--voice-preview") == 0) return icarus_voice_run(0, NULL, 1);
    if (argc == 2 && strcmp(argv[1], "--voice-guide") == 0) return icarus_voice_run(0, NULL, 0);
    if (argc == 2 && strcmp(argv[1], "--voice-execute") == 0) return icarus_voice_run(1, NULL, 0);
    if (argc == 3 && (strcmp(argv[1], "--voice-preview-wav") == 0 ||
                      strcmp(argv[1], "--voice-execute-wav") == 0)) {
        wchar_t path[1024];
        if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, argv[2], -1, path, 1024)) return 2;
        return icarus_voice_run(1, path, strcmp(argv[1], "--voice-preview-wav") == 0);
    }
    if (argc == 2 && strcmp(argv[1], "--vision-smoke") == 0) return icarus_vision_smoke();
    if (argc == 2 && strcmp(argv[1], "--cursor-check") == 0) return icarus_cursor_check();
    if (argc == 4 && strcmp(argv[1], "--remember") == 0) {
        if (mem_init(&g_memory, "memory/icarus.md") != MEM_OK ||
            mem_load(&g_memory) != MEM_OK ||
            mem_set_pref(&g_memory, argv[2], argv[3]) != MEM_OK ||
            mem_save(&g_memory) != MEM_OK) return 1;
        puts("Preference saved.");
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--recall") == 0) {
        char value[MEM_MAX_VALUE_CHARS];
        if (mem_init(&g_memory, "memory/icarus.md") != MEM_OK ||
            mem_load(&g_memory) != MEM_OK ||
            !mem_get_pref(&g_memory, argv[2], value, sizeof(value))) return 1;
        puts(value);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--session") == 0)
        return icarus_session_run(argv[2], 0);
    if (argc == 3 && strcmp(argv[1], "--session-execute") == 0)
        return icarus_session_run(argv[2], 1);
    if (argc == 2 && strcmp(argv[1], "--live-check") == 0) return run_live_check();
    if (argc == 2 && strcmp(argv[1], "--mic-check") == 0) return run_mic_check();
    if (argc == 2 && strcmp(argv[1], "--demo") == 0)
        return run_demo(L"Icarus live demo: capture, safety gate and desktop input.");
    if (argc == 3 && strcmp(argv[1], "--demo-voice") == 0) {
        if (strcmp(argv[2], "hello") == 0) return run_demo(L"Hello Icarus");
        if (strcmp(argv[2], "morning") == 0) return run_demo(L"Good morning Icarus");
        return 2;
    }
    if (argc > 1) {
        if (strcmp(argv[1], "--version") == 0) {
            printf("%s\n", ICARUS_VERSION_LINE);
            return 0;
        }
        synthetic = strcmp(argv[1], "--self-test-headless") == 0;
        if (!synthetic && strcmp(argv[1], "--self-test") != 0) {
            printf("usage: icarus.exe [--session TASK | --session-execute TASK | --remember KEY VALUE | --recall KEY | --self-test | --self-test-headless | --live-check | --mic-check | --demo | --version]\n");
            return 2;
        }
    }

    memset(&g_ctx, 0, sizeof(g_ctx));

    report_stage("ram_job_self_apply",
                 kernel_job_self_apply(&g_ctx),
                 "100 MB Win32 Job Object self-assigned");
    report_stage("control_state_qpc",
                 kernel_control_init(&g_ctx),
                 "QueryPerformanceFrequency + sg_control_init");
    (void)kernel_allowlist_init(&g_ctx);

    report_stage("st_ring_frame_capture_diff",
                 perception_capture_diff(&g_ctx, synthetic),
                 synthetic ? "synthetic frame/diff; GDI capture skipped" :
                 "GDI capture/diff -> 64x64 dirty tiles in ST-Ring");
    report_stage("audio_pcm_vad_ptt",
                 audio_pcm_vad_ptt(&g_ctx),
                 "32 KB 1s PCM ring + VAD start/end + Ctrl+Space PTT");
    report_stage("apl_ledger_record_valid",
                 perception_apl_record_valid(&g_ctx),
                 "frame+audio correlated APL intent valid on QPC");
    report_stage("hud_guide_box_callout_dot",
                 hud_guide_scene(&g_ctx),
                 "GUIDE mode + box + callout + live red dot");
    report_stage("memory_preferences_procedure", memory_self_check(),
                 "in-memory preference and draft procedure lookup");
    report_stage("bounded_recovery", recovery_self_check(),
                 "three failed attempts transition to GUIDE");
    report_stage("actuator_allow_dry_run",
                 actuator_allow_dry_run(&g_ctx),
                 "SG_ACT_GUI_INPUT click ALLOW dry_run=true");
    report_stage("actuator_deny_unconfirmed_publish",
                 actuator_deny_unconfirmed_publish(&g_ctx),
                 "RED YouTube publish unconfirmed -> SG_DENY_UNCONFIRMED");
    report_stage("actuator_deny_protected_windows_path",
                 actuator_deny_protected_path(&g_ctx),
                 "C:\\Windows\\System32 path -> SG_DENY_PROTECTED");
    report_stage("actuator_deny_untrusted_prompt_injection",
                 actuator_deny_untrusted_prompt(&g_ctx),
                 "untrusted screen text -> SG_DENY_PROMPT_INJ");
    report_stage("allowlist_disabled_denies_sandbox_delete",
                 allowlist_disabled_denies(&g_ctx),
                 "disabled default -> draft-and-pause deny");
    report_stage("allowlist_enabled_only_sandbox_file",
                 allowlist_enabled_only_sandbox_file(&g_ctx),
                 "enabled -> sandbox single file only");
    report_stage("human_preempt_drops_inflight_apl_intent",
                 human_preempt_drops_apl_intent(&g_ctx),
                 "physical input preempts in-flight APL intent");
    report_stage("killswitch_double_escape_blocks_actuator",
                 killswitch_double_escape_blocks_actuator(&g_ctx),
                 "double-Escape kill-switch blocks actuator");
    report_stage("ram_budget_under_100mb",
                 kernel_ram_budget(&g_ctx),
                 "measured working set below 100 MB");

    printf("SELF-TEST SUMMARY: %d/%d stages passed (%s)\n",
           g_stage_total - g_stage_failures, g_stage_total,
           g_stage_failures == 0 ? "PASS" : "FAIL");
    fflush(stdout);
    return g_stage_failures == 0 ? 0 : 1;
}
