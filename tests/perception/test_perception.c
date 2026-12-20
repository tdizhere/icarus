/*
 * test_perception.c - deterministic zero-heap test suite for ST-Ring (TKT-011)
 * and APL Dual-Clock Ledger (TKT-012).
 * Compiles under: gcc -Wall -Wextra -Werror -std=c11 -O2 -s
 *                 perception.c test_perception.c -o test_perception.exe -lgdi32
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#define PSAPI_VERSION 2

#include <windows.h>
#include <psapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "perception.h"

#define TEST_QPC_FREQ       10000000LL
#define TEST_TICKS_PER_MS   (TEST_QPC_FREQ / 1000LL)
#define TEST_MAX_RAM_BYTES  (25ULL * 1024ULL * 1024ULL) /* 25 MB */

#define HD_W                1920u
#define HD_H                1080u
#define HD_STRIDE           (HD_W * 4u)
#define HD_TILES_X          ((HD_W + ST_TILE_SIZE - 1u) / ST_TILE_SIZE) /* 30 */
#define HD_TILES_Y          ((HD_H + ST_TILE_SIZE - 1u) / ST_TILE_SIZE) /* 17 */
#define HD_TILES_TOTAL      (HD_TILES_X * HD_TILES_Y)                   /* 510 */

/* Zero-heap static test fixtures. */
static uint8_t         g_hd_frame[HD_STRIDE * HD_H]; /* 7.91 MB */
static st_dirty_rect_t g_rects[HD_TILES_TOTAL];
static uint8_t         g_tile_out[ST_TILE_BYTES_BGRA];

static int g_pass = 0;
static int g_fail = 0;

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

static void fill_pattern(uint8_t *buf, uint32_t w, uint32_t h, uint32_t stride, uint8_t seed)
{
    uint32_t y;
    for (y = 0u; y < h; ++y) {
        uint8_t *row = buf + (size_t)y * (size_t)stride;
        uint8_t val = (uint8_t)(seed + (y & 0x3Fu));
        memset(row, val, (size_t)w * 4u);
    }
}

static void mutate_rect(uint8_t *buf,
                        uint32_t stride,
                        uint32_t x,
                        uint32_t y,
                        uint32_t w,
                        uint32_t h,
                        uint8_t  xor_mask)
{
    uint32_t row, col;
    for (row = 0u; row < h; ++row) {
        uint8_t *p = buf + (size_t)(y + row) * (size_t)stride + (size_t)x * 4u;
        for (col = 0u; col < w * 4u; ++col) {
            p[col] ^= xor_mask;
        }
    }
}

static bool ring_invariants_ok(const st_ring_t *r)
{
    if (!r || !r->buf) return false;
    if ((r->cap_bytes & 7u) != 0u) return false;
    if (r->used_bytes > r->cap_bytes) return false;
    if (r->head >= r->cap_bytes || r->tail >= r->cap_bytes) return false;
    if (r->count == 0u && (r->used_bytes != 0u || r->payload_bytes != 0u ||
                           r->head != 0u || r->tail != 0u)) {
        return false;
    }
    if (r->payload_bytes > r->used_bytes) return false;
    return true;
}

/* ------------------------------------------------------------------------- */
/* 1. ST-Ring: 1080p identical, 1-tile, multi-tile, edge tile, max emit cap  */
/* ------------------------------------------------------------------------- */
static void test_st_ring_dirty_rects(void)
{
    st_ring_t r;
    st_ingest_result_t res;
    st_entry_header_t hdr;
    const uint8_t *peek_ptr = NULL;
    size_t i;

    printf("\n== Group 1: ST-Ring 1080p Dirty Rects & Max Emission Cap ==\n");
    check(st_ring_init_default(&r, 0u), "1.1 default ST-Ring init succeeds");
    check(r.cap_bytes == ST_DEFAULT_RING_BYTES, "1.2 default cap equals 4 MB");

    fill_pattern(g_hd_frame, HD_W, HD_H, HD_STRIDE, 0x21u);

    /* First frame primes all 510 tiles (header-only so all 510 stay in ring). */
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               1000LL, 1ULL, 0u, false,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.3 initial 1080p frame ingest succeeds");
    check(res.first_frame && res.tiles_total == HD_TILES_TOTAL &&
          res.tiles_dirty == HD_TILES_TOTAL && res.rects_emitted == HD_TILES_TOTAL &&
          res.entries_dropped == 0u && ring_invariants_ok(&r),
          "1.4 initial frame emits 510 tiles with zero drops");

    while (st_ring_pop(&r, &hdr, NULL, 0u)) {}
    check(r.count == 0u && ring_invariants_ok(&r), "1.5 drained ring cleanly to empty");

    /* Identical frame -> 0 dirty rects. */
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               2000LL, 2ULL, 0u, true,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.6 identical 1080p frame ingest succeeds");
    check(res.tiles_dirty == 0u && res.rects_emitted == 0u &&
          res.entries_pushed == 0u && r.count == 0u,
          "1.7 identical frame emits 0 dirty rects");

    /* Single 1-pixel mutation inside tile (128, 64). */
    mutate_rect(g_hd_frame, HD_STRIDE, 130u, 70u, 1u, 1u, 0xFFu);
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               3000LL, 3ULL, 0u, true,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.8 1-tile mutation ingest succeeds");
    check(res.tiles_dirty == 1u && res.rects_emitted == 1u &&
          g_rects[0].x == 128u && g_rects[0].y == 64u &&
          g_rects[0].w == 64u && g_rects[0].h == 64u,
          "1.9 exact 1 dirty rect at (128,64,64x64)");

    /* Verify zero-copy peek and exact pixel payload integrity. */
    check(st_ring_peek(&r, &hdr, &peek_ptr) && peek_ptr != NULL &&
          hdr.kind == ST_ENTRY_DIRTY_TILE && hdr.payload_bytes == ST_TILE_BYTES_BGRA &&
          hdr.frame_seq == 3ULL && hdr.qpc_tick == 3000LL,
          "1.10 zero-copy peek matches pushed tile metadata");
    check(st_ring_pop(&r, &hdr, g_tile_out, sizeof(g_tile_out)) &&
          hdr.payload_bytes == ST_TILE_BYTES_BGRA,
          "1.11 pop single tile payload succeeds");
    {
        bool rows_match = true;
        uint32_t row;
        for (row = 0u; row < 64u; ++row) {
            const uint8_t *src = g_hd_frame + (size_t)(64u + row) * HD_STRIDE + 128u * 4u;
            if (memcmp(g_tile_out + (size_t)row * 256u, src, 256u) != 0) {
                rows_match = false;
                break;
            }
        }
        check(rows_match, "1.12 popped 64x64 BGRA tile matches frame byte-for-byte");
    }

    /* Multi-tile mutation: 4 interior tiles + 1 partial bottom-edge tile (1080%64=56). */
    mutate_rect(g_hd_frame, HD_STRIDE, 0u, 0u, 10u, 10u, 0x5Au);
    mutate_rect(g_hd_frame, HD_STRIDE, 64u * 5u, 64u * 2u, 4u, 4u, 0x33u);
    mutate_rect(g_hd_frame, HD_STRIDE, 64u * 10u + 60u, 64u * 3u + 60u, 8u, 8u, 0xAAu); /* straddles 2x2=4 tiles! */
    mutate_rect(g_hd_frame, HD_STRIDE, 1856u, 1024u, 64u, 56u, 0x77u); /* bottom-right edge tile */
    /* Total dirty tiles: (0,0) + (320,128) + 4 straddled + (1856,1024) = 7 tiles. */
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               4000LL, 4ULL, 0u, true,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.13 multi-tile mutation ingest succeeds");
    check(res.tiles_dirty == 7u && res.rects_emitted == 7u && res.entries_pushed == 7u,
          "1.14 exact 7 dirty rects emitted (incl. 2x2 straddle + 64x56 edge tile)");
    check(g_rects[6].x == 1856u && g_rects[6].y == 1024u &&
          g_rects[6].w == 64u && g_rects[6].h == 56u,
          "1.15 partial edge tile dimensions clamped to 64x56");
    while (st_ring_pop(&r, &hdr, NULL, 0u)) {}

    /* Test max_dirty_rects cap = 3 with 5 mutated tiles -> 3 now, 2 on next tick. */
    for (i = 0u; i < 5u; ++i) {
        mutate_rect(g_hd_frame, HD_STRIDE, (uint32_t)(i * 64u), 512u, 2u, 2u, 0x11u);
    }
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               5000LL, 5ULL, 3u, false,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.16 capped ingest (max=3) succeeds");
    check(res.tiles_dirty == 5u && res.rects_emitted == 3u && r.count == 3u,
          "1.17 max_dirty_rects=3 emitted exactly 3 of 5 dirty tiles");
    check(st_ring_ingest_frame(&r, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                               6000LL, 6ULL, 3u, false,
                               g_rects, HD_TILES_TOTAL, &res),
          "1.18 follow-up ingest catches remaining dirty tiles");
    check(res.tiles_dirty == 2u && res.rects_emitted == 2u && r.count == 5u,
          "1.19 remaining 2 dirty tiles emitted on next tick without loss");
}

/* ------------------------------------------------------------------------- */
/* 2. ST-Ring: Occlusion Markers & Resolution Change                         */
/* ------------------------------------------------------------------------- */
static void test_st_ring_occlusion(void)
{
    static uint8_t small_buf[16u * 1024u];
    static uint64_t small_hashes[16];
    static uint8_t f_a[128u * 4u * 64u];
    static uint8_t f_b[64u * 4u * 64u];
    st_ring_t r;
    st_ingest_result_t res;
    st_entry_header_t hdr;

    printf("\n== Group 2: ST-Ring Occlusion Markers & Resolution Change ==\n");
    check(st_ring_init(&r, small_buf, sizeof(small_buf), small_hashes, 16u, 0u),
          "2.1 small caller-supplied ring init succeeds");

    memset(f_a, 0x42, sizeof(f_a));
    memset(f_b, 0x42, sizeof(f_b));

    check(st_ring_ingest_frame(&r, f_a, 128u, 64u, 128u * 4u, 100LL, 1ULL, 0u, false,
                               NULL, 0u, &res) && res.rects_emitted == 2u,
          "2.2 primed 128x64 frame (2 tiles)");
    while (st_ring_pop(&r, &hdr, NULL, 0u)) {}

    /* Emit explicit MPO + hidden occlusion marker invalidating hashes. */
    check(st_ring_emit_occlusion(&r, 200LL, 2ULL, 0u, 0u, 128u, 64u,
                                 ST_OCCL_MPO_OVERLAY | ST_OCCL_WINDOW_HIDDEN, true),
          "2.3 explicit MPO/occlusion marker emitted");
    check(st_ring_pop(&r, &hdr, NULL, 0u) &&
          hdr.kind == ST_ENTRY_OCCLUSION &&
          hdr.flags == (ST_OCCL_MPO_OVERLAY | ST_OCCL_WINDOW_HIDDEN) &&
          hdr.payload_bytes == 0u && hdr.w == 128u && hdr.h == 64u,
          "2.4 popped occlusion marker preserves kind, flags, and rect");

    /* Same pixels after invalidation MUST re-emit all 2 tiles. */
    check(st_ring_ingest_frame(&r, f_a, 128u, 64u, 128u * 4u, 300LL, 3ULL, 0u, false,
                               NULL, 0u, &res) && res.rects_emitted == 2u,
          "2.5 hash invalidation forces clean re-emit on next frame");
    while (st_ring_pop(&r, &hdr, NULL, 0u)) {}

    /* Resolution change automatically emits ST_OCCL_RES_CHANGE marker. */
    check(st_ring_ingest_frame(&r, f_b, 64u, 64u, 64u * 4u, 400LL, 4ULL, 0u, false,
                               NULL, 0u, &res) && res.resolution_changed,
          "2.6 resolution change detected (128x64 -> 64x64)");
    check(st_ring_pop(&r, &hdr, NULL, 0u) &&
          hdr.kind == ST_ENTRY_OCCLUSION && (hdr.flags & ST_OCCL_RES_CHANGE) != 0u,
          "2.7 resolution change emitted ST_OCCL_RES_CHANGE marker");
    check(st_ring_pop(&r, &hdr, NULL, 0u) && hdr.kind == ST_ENTRY_DIRTY_TILE,
          "2.8 resized tile emitted after resolution-change marker");
}

/* ------------------------------------------------------------------------- */
/* 3. ST-Ring: Drop-Oldest Wrap Stress (Awkward Cap, Mixed Payloads, Stride) */
/* ------------------------------------------------------------------------- */
static void test_st_ring_drop_oldest_stress(void)
{
    /* Deliberately awkward non-power-of-two capacity to exercise slack fold + wrap pad. */
    static uint8_t tiny_buf[504]; /* 10 * 48 = 480 + 24 bytes slack */
    static uint64_t tiny_hashes[4];
    static uint8_t px_buf[8u * 8u * 4u]; /* 256 bytes */
    st_ring_t r;
    st_entry_header_t hdr;
    uint32_t i;
    bool inv_ok = true;
    uint64_t last_seq = 0ULL;
    bool order_ok = true;
    uint32_t popped = 0u;

    printf("\n== Group 3: ST-Ring Drop-Oldest Burst & Wrap Invariants ==\n");
    check(st_ring_init(&r, tiny_buf, sizeof(tiny_buf), tiny_hashes, 4u, 0u),
          "3.1 awkward 504-byte ring init succeeds");

    /* Reject entry larger than entire ring cap without corrupting ring. */
    check(!st_ring_push_tile(&r, 1LL, 1ULL, 0u, 0u, 64u, 64u, 0x1ULL, 0u,
                             g_tile_out, ST_TILE_BYTES_BGRA),
          "3.2 oversized tile exceeding ring cap rejected fail-closed");
    check(ring_invariants_ok(&r) && r.count == 0u, "3.3 ring untouched after rejection");

    /* Burst 500 mixed header-only + pixel + occlusion entries into 504 B ring. */
    for (i = 1u; i <= 500u; ++i) {
        bool ok;
        if ((i % 7u) == 0u) {
            ok = st_ring_emit_occlusion(&r, (int64_t)i * 10LL, (uint64_t)i,
                                        0u, 0u, 64u, 64u, ST_OCCL_MPO_OVERLAY, false);
        } else if ((i % 3u) == 0u) {
            memset(px_buf, (int)(i & 0xFFu), sizeof(px_buf));
            ok = st_ring_push_tile(&r, (int64_t)i * 10LL, (uint64_t)i,
                                   0u, 0u, 8u, 8u, (uint64_t)i * 131ULL, 0u,
                                   px_buf, sizeof(px_buf));
        } else {
            ok = st_ring_push_tile(&r, (int64_t)i * 10LL, (uint64_t)i,
                                   (uint16_t)(i & 0x3Fu), 0u, 64u, 64u,
                                   (uint64_t)i, 0u, NULL, 0u);
        }
        if (!ok || !ring_invariants_ok(&r)) {
            inv_ok = false;
            break;
        }
    }
    check(inv_ok, "3.4 500-entry mixed burst preserved all byte-cap invariants");
    check(r.used_bytes <= r.cap_bytes && r.pushed_total == 500ULL &&
          r.dropped_total > 400ULL && r.count > 0u,
          "3.5 drop-oldest wrapped cleanly without blocking or exceeding cap");

    /* Surviving entries must be strictly increasing newest sequences, ending at 500. */
    while (st_ring_pop(&r, &hdr, px_buf, sizeof(px_buf))) {
        if (hdr.frame_seq <= last_seq) order_ok = false;
        if (hdr.kind == ST_ENTRY_DIRTY_TILE && hdr.payload_bytes == sizeof(px_buf)) {
            if (px_buf[0] != (uint8_t)(hdr.frame_seq & 0xFFu) ||
                px_buf[sizeof(px_buf) - 1u] != (uint8_t)(hdr.frame_seq & 0xFFu)) {
                order_ok = false;
            }
        }
        last_seq = hdr.frame_seq;
        ++popped;
    }
    check(order_ok && popped > 0u && last_seq == 500ULL && ring_invariants_ok(&r),
          "3.6 surviving entries are newest in exact FIFO order with intact pixels");

    /* Full 1080p pixel burst exceeding 4 MB default ring (510 * 16 KB = 8 MB > 4 MB). */
    {
        st_ring_t big;
        st_ingest_result_t res;
        check(st_ring_init_default(&big, 0u), "3.7 default 4 MB ring re-init for burst");
        fill_pattern(g_hd_frame, HD_W, HD_H, HD_STRIDE, 0x55u);
        check(st_ring_ingest_frame(&big, g_hd_frame, HD_W, HD_H, HD_STRIDE,
                                   9000LL, 9ULL, 0u, true, NULL, 0u, &res),
              "3.8 full 1080p pixel burst (8 MB into 4 MB cap) succeeds non-blocking");
        check(res.entries_pushed == HD_TILES_TOTAL && res.entries_dropped > 200u &&
              big.used_bytes <= ST_DEFAULT_RING_BYTES && ring_invariants_ok(&big),
              "3.9 4 MB cap strictly enforced under 8 MB burst via drop-oldest");
    }

    /* Non-packed stride test (width=64, stride=320 > 256). */
    {
        static uint8_t stride_frame[320u * 64u];
        static uint8_t sbuf[32u * 1024u];
        static uint64_t shashes[4];
        st_ring_t sr;
        st_ingest_result_t sres;
        uint32_t row;

        memset(stride_frame, 0xAA, sizeof(stride_frame));
        for (row = 0u; row < 64u; ++row) {
            memset(stride_frame + (size_t)row * 320u, (int)(row & 0x7Fu), 256u);
        }
        check(st_ring_init(&sr, sbuf, sizeof(sbuf), shashes, 4u, 0u) &&
              st_ring_ingest_frame(&sr, stride_frame, 64u, 64u, 320u,
                                   100LL, 1ULL, 0u, true, NULL, 0u, &sres) &&
              st_ring_pop(&sr, &hdr, g_tile_out, sizeof(g_tile_out)),
              "3.10 padded-stride ingest and pop succeed");
        check(hdr.payload_bytes == ST_TILE_BYTES_BGRA &&
              g_tile_out[0] == 0u && g_tile_out[63u * 256u] == 63u,
              "3.11 padded-stride payload excludes row padding bytes");
        check(!st_ring_ingest_frame(&sr, stride_frame, 64u, 64u, 200u,
                                    200LL, 2ULL, 0u, true, NULL, 0u, &sres),
              "3.12 undersized stride rejected fail-closed");
    }
}

/* ------------------------------------------------------------------------- */
/* 4. Optional GDI Helper Bounds Checks (No Desktop Capture in CI)           */
/* ------------------------------------------------------------------------- */
static void test_gdi_bounds(void)
{
    st_gdi_capture_t cap;
    memset(&cap, 0, sizeof(cap));

    printf("\n== Group 4: GDI Helper Fail-Closed Bounds Checks ==\n");
    check(!st_gdi_init(NULL, 64u, 64u, 0u), "4.1 NULL cap rejected");
    check(!st_gdi_init(&cap, 0u, 64u, 0u), "4.2 zero width rejected");
    check(!st_gdi_init(&cap, ST_MAX_FRAME_WIDTH + 1u, 64u, 0u), "4.3 oversize width rejected");
    check(!st_gdi_init(&cap, 1920u, 1080u, 1024u), "4.4 frame exceeding max_bytes rejected");
    check(!st_gdi_grab(&cap, 0, 0, g_tile_out, sizeof(g_tile_out)), "4.5 grab on uninit cap rejected");
    st_gdi_shutdown(&cap);
    check(!cap.initialized, "4.6 shutdown on empty cap is safe and idempotent");
}

/* ------------------------------------------------------------------------- */
/* 5. APL Dual-Clock Monotonic Ledger & < 1 ms Epoch Invalidation            */
/* ------------------------------------------------------------------------- */
static void test_apl_ledger(void)
{
    apl_ledger_t apl;
    apl_entry_t e, found;
    sg_control_state_t st;
    int64_t real_freq, t0, t1, i;
    double avg_us;
    bool all_valid = true;

    printf("\n== Group 5: APL Monotonic QPC Ledger & Stale-Epoch Invalidation ==\n");
    real_freq = apl_qpc_freq();
    t0 = apl_qpc_now();
    t1 = apl_qpc_now();
    check(real_freq > 0 && t0 > 0 && t1 >= t0, "5.1 real Win32 QPC clock is positive & monotonic");

    check(apl_init_default(&apl, TEST_QPC_FREQ, 1), "5.2 default APL init succeeds");
    sg_control_init(&st, TEST_QPC_FREQ, 500);
    st.epoch = 1;

    /* Valid entry at epoch 1. */
    memset(&e, 0, sizeof(e));
    e.qpc_tick = 100000LL;
    e.frame_seq = 10ULL;
    e.audio_qpc = 99500LL;
    e.intent_id = 1001ULL;
    e.epoch = 1;
    e.flags = APL_FLAG_FRAME_SYNC | APL_FLAG_AUDIO_SYNC | APL_FLAG_INTENT_OPEN;
    check(apl_record(&apl, &e), "5.3 record valid dual-clock entry succeeds");

    /* Backwards qpc_tick rejected (simulates wall-clock NTP backward jump). */
    e.qpc_tick = 99999LL;
    e.intent_id = 1002ULL;
    check(!apl_record(&apl, &e) && apl.rejected_qpc == 1ULL,
          "5.4 backwards qpc_tick rejected cleanly");

    /* Non-positive qpc_tick rejected. */
    e.qpc_tick = 0LL;
    check(!apl_record(&apl, &e) && apl.rejected_qpc == 2ULL,
          "5.5 zero qpc_tick rejected cleanly");

    /* Backwards audio_qpc rejected. */
    e.qpc_tick = 100100LL;
    e.audio_qpc = 99400LL;
    check(!apl_record(&apl, &e) && apl.rejected_qpc == 3ULL,
          "5.6 backwards audio_qpc rejected cleanly");

    /* Equal qpc_tick accepted (monotonic non-decreasing). */
    e.qpc_tick = 100000LL;
    e.audio_qpc = 99500LL;
    e.intent_id = 1003ULL;
    check(apl_record(&apl, &e), "5.7 equal qpc_tick accepted");

    /* Valid lookup within age window and matching epoch. */
    check(apl_is_intent_valid(&apl, &st, 1001ULL, 100000LL + 500LL * TEST_TICKS_PER_MS, 2000),
          "5.8 valid intent passes within age window & matching epoch");

    /* Expired age rejected. */
    check(!apl_is_intent_valid(&apl, &st, 1001ULL, 100000LL + 2500LL * TEST_TICKS_PER_MS, 2000),
          "5.9 expired intent rejected beyond max_age_ms");

    /* Backwards now_qpc rejected. */
    check(!apl_is_intent_valid(&apl, &st, 1001ULL, 99000LL, 2000),
          "5.10 backwards now_qpc rejected fail-closed");

    /* Human preemption on sg_control_state_t invalidates immediately. */
    st.human_preempt = 1;
    check(!apl_is_intent_valid(&apl, &st, 1001ULL, 100500LL, 2000),
          "5.11 human_preempt invalidates intent immediately");
    st.human_preempt = 0;

    /* Kill-switch active invalidates immediately. */
    st.kill_active = 1;
    check(!apl_is_intent_valid(&apl, &st, 1001ULL, 100500LL, 2000),
          "5.12 kill_active invalidates intent immediately");
    st.kill_active = 0;

    /* sg_control_state_t epoch bump invalidates even before apl_invalidate_epoch. */
    st.epoch = 2;
    check(!apl_is_intent_valid(&apl, &st, 1001ULL, 100500LL, 2000),
          "5.13 control-state stale epoch invalidates intent");

    /* APL epoch bump invalidates even with st == NULL. */
    check(!apl_invalidate_epoch(&apl, 0) && !apl_invalidate_epoch(&apl, 1),
          "5.14 backwards or same-epoch bump rejected");
    check(apl_invalidate_epoch(&apl, 2), "5.15 monotonic epoch bump to 2 succeeds");
    check(!apl_is_intent_valid(&apl, NULL, 1001ULL, 100500LL, 2000),
          "5.16 stale-epoch intent rejected with st=NULL");

    /* Occluded/invalidated flag rejected even on current epoch. */
    e.qpc_tick = 101000LL;
    e.audio_qpc = 100500LL;
    e.intent_id = 1004ULL;
    e.epoch = 2;
    e.flags = APL_FLAG_FRAME_SYNC | APL_FLAG_OCCLUDED;
    check(apl_record(&apl, &e) &&
          !apl_is_intent_valid(&apl, &st, 1004ULL, 101500LL, 2000),
          "5.17 occluded intent rejected fail-closed");

    /* Wrap-around test: push 300 entries into 256-slot ring (drops oldest 44). */
    apl_reset(&apl, 5);
    st.epoch = 5;
    for (i = 1; i <= 300; ++i) {
        memset(&e, 0, sizeof(e));
        e.qpc_tick = 200000LL + i * 100LL;
        e.frame_seq = (uint64_t)i;
        e.intent_id = (uint64_t)(5000 + i);
        e.epoch = 5;
        e.flags = APL_FLAG_FRAME_SYNC | APL_FLAG_INTENT_OPEN;
        if (!apl_record(&apl, &e)) all_valid = false;
    }
    check(all_valid && apl.count == APL_DEFAULT_CAPACITY && apl.dropped_total == 44ULL,
          "5.18 APL ring wrapped 300 into 256 slots (dropped_total=44)");
    check(!apl_find_intent(&apl, 5001ULL, &found) &&
          apl_find_intent(&apl, 5300ULL, &found) && found.frame_seq == 300ULL,
          "5.19 oldest intent evicted, newest intent intact");

    /* Latency proof: 10,000 worst-case epoch lookups must average << 1 ms. */
    {
        int64_t s0, s1;
        volatile bool sink = false;
        (void)apl_invalidate_epoch(&apl, 6);
        s0 = apl_qpc_now();
        for (i = 0; i < 10000; ++i) {
            /* Lookup missing/stale intent -> full 256-slot scan worst case. */
            sink ^= apl_is_intent_valid(&apl, NULL, 999999ULL, 250000LL, 2000);
        }
        s1 = apl_qpc_now();
        avg_us = (((double)(s1 - s0) * 1000000.0) / (double)real_freq) / 10000.0;
        printf("INFO: apl_is_intent_valid avg worst-case lookup = %.3f us (sink=%d)\n",
               avg_us, sink ? 1 : 0);
        check(avg_us < 1000.0, "5.20 apl_is_intent_valid worst-case latency < 1 ms (1000 us)");
    }
}

/* ------------------------------------------------------------------------- */
/* 6. Real Working-Set RAM Budget (< 25 MB worst-case touched pages)         */
/* ------------------------------------------------------------------------- */
static void test_ram_budget(void)
{
    st_ring_t r;
    apl_ledger_t apl;
    size_t rss, static_bytes;

    printf("\n== Group 6: Real RAM Budget & Static Buffer Footprint ==\n");
    check(st_ring_init_default(&r, 0u), "6.1 default ring ready for RAM measurement");
    check(apl_init_default(&apl, TEST_QPC_FREQ, 0), "6.2 default APL ready for RAM measurement");

    /* Touch every page of backing buffers + 1080p frame so RSS reflects true footprint. */
    memset(r.buf, 0xA5, r.cap_bytes);
    memset(apl.entries, 0, apl.capacity * sizeof(apl_entry_t));
    memset(g_hd_frame, 0x5A, sizeof(g_hd_frame));

    rss = get_rss_bytes();
    static_bytes = st_ring_default_static_bytes() + apl_default_static_bytes();
    printf("INFO: RSS_BYTES=%zu (%.2f MB) STATIC_BUFFER_BYTES=%zu (%.2f MB)\n",
           rss, (double)rss / (1024.0 * 1024.0),
           static_bytes, (double)static_bytes / (1024.0 * 1024.0));

    check(rss > 0u && rss < TEST_MAX_RAM_BYTES,
          "6.3 real process RAM (incl. touched 4 MB ST-Ring + 7.91 MB 1080p frame) < 25 MB");
    check(static_bytes < (5u * 1024u * 1024u),
          "6.4 module static buffers strictly < 5 MB");
}

int main(void)
{
    printf("=== Skydive-OS Perception Tests (ST-Ring TKT-011 + APL TKT-012) ===\n");
    test_st_ring_dirty_rects();
    test_st_ring_occlusion();
    test_st_ring_drop_oldest_stress();
    test_gdi_bounds();
    test_apl_ledger();
    test_ram_budget();

    printf("\n=== Summary: %d [PASS], %d [FAIL] ===\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
