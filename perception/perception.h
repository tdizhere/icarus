#ifndef SKYDIVE_PERCEPTION_H
#define SKYDIVE_PERCEPTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "safety_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* ST-Ring: Fixed-cap 64x64 dirty-rect screen tile ring (Ticket TKT-011)     */
/* Zero heap allocations; strict byte cap; drop-oldest non-blocking policy.  */
/* ========================================================================= */

#define ST_TILE_SIZE            64u
#define ST_TILE_BYTES_BGRA      (ST_TILE_SIZE * ST_TILE_SIZE * 4u) /* 16,384 B */
#define ST_DEFAULT_RING_BYTES   (4u * 1024u * 1024u)               /* 4 MB     */
#define ST_DEFAULT_MAX_TILES    1024u /* covers up to 2560x1440 (40x23=920) */
#define ST_MAX_FRAME_WIDTH      3840u
#define ST_MAX_FRAME_HEIGHT     2160u
#define ST_VALID_WORDS          (ST_DEFAULT_MAX_TILES / 64u)

typedef enum {
    ST_ENTRY_NONE       = 0,
    ST_ENTRY_DIRTY_TILE = 1,
    ST_ENTRY_OCCLUSION  = 2,
    ST_ENTRY_WRAP_PAD   = 0xFFFFu /* internal circular-wrap sentinel */
} st_entry_kind_t;

typedef enum {
    ST_OCCL_NONE          = 0u,
    ST_OCCL_MPO_OVERLAY   = (1u << 0), /* MPO plane / hardware overlay       */
    ST_OCCL_WINDOW_HIDDEN = (1u << 1), /* occluded / lock / secure desktop   */
    ST_OCCL_RES_CHANGE    = (1u << 2), /* display mode / resolution change   */
    ST_OCCL_DWM_RESET     = (1u << 3), /* DWM composition / access lost      */
    ST_OCCL_DROPPED_BURST = (1u << 4)  /* marker noting prior burst drops    */
} st_occlusion_flags_t;

/* Fixed 48-byte, 8-byte-aligned header preceding every ring entry payload. */
typedef struct {
    uint64_t frame_seq;
    int64_t  qpc_tick;
    uint64_t tile_hash;
    uint32_t total_bytes;    /* header + aligned payload (+ folded slack) */
    uint32_t payload_bytes;  /* exact pixel bytes (0 for occlusion/meta)  */
    uint32_t flags;          /* st_occlusion_flags_t / tile flags         */
    uint16_t kind;           /* st_entry_kind_t                           */
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint16_t reserved;
} st_entry_header_t;

typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint64_t tile_hash;
} st_dirty_rect_t;

typedef struct {
    uint32_t tiles_total;
    uint32_t tiles_dirty;
    uint32_t rects_emitted;
    uint32_t entries_pushed;
    uint32_t entries_dropped;
    bool     first_frame;
    bool     resolution_changed;
} st_ingest_result_t;

typedef struct {
    uint8_t  *buf;
    size_t    cap_bytes;      /* rounded down to 8-byte alignment */
    size_t    head;           /* write cursor [0, cap_bytes)      */
    size_t    tail;           /* read cursor  [0, cap_bytes)      */
    size_t    used_bytes;     /* live ring occupancy <= cap_bytes */
    size_t    payload_bytes;  /* sum of live entry payload_bytes  */
    uint32_t  count;          /* live logical entries             */
    uint32_t  max_entries;    /* optional count cap (0 = byte-only) */
    uint64_t  pushed_total;
    uint64_t  dropped_total;
    uint64_t  dropped_bytes;  /* logical entry bytes dropped      */
    uint64_t *prev_hashes;
    size_t    prev_hash_cap;
    uint64_t  valid_bits[ST_VALID_WORDS];
    uint32_t  grid_cols;
    uint32_t  grid_rows;
    uint32_t  frame_width;
    uint32_t  frame_height;
    bool      hashes_valid;
} st_ring_t;

/* Initialize with caller-supplied fixed backing buffers (zero heap). */
bool st_ring_init(st_ring_t *r,
                  uint8_t   *backing_buf,
                  size_t     backing_cap,
                  uint64_t  *hash_buf,
                  size_t     hash_cap,
                  uint32_t   max_entries);

/* Initialize backed by module-static fixed buffers (ST_DEFAULT_RING_BYTES). */
bool st_ring_init_default(st_ring_t *r, uint32_t max_entries);

/* Reset ring contents and tile hash validity without changing backing memory. */
void st_ring_reset(st_ring_t *r);

/* Fast 64-bit FNV-1a/word-mix hash for a single BGRA rectangle. */
uint64_t st_hash_tile_bgra(const uint8_t *frame,
                           uint32_t       stride_bytes,
                           uint32_t       x,
                           uint32_t       y,
                           uint32_t       w,
                           uint32_t       h);

/* Push a single dirty tile (bgra_pixels optional; NULL => header-only). */
bool st_ring_push_tile(st_ring_t     *r,
                       int64_t        qpc_tick,
                       uint64_t       frame_seq,
                       uint16_t       x,
                       uint16_t       y,
                       uint16_t       w,
                       uint16_t       h,
                       uint64_t       tile_hash,
                       uint32_t       flags,
                       const uint8_t *bgra_pixels,
                       uint32_t       pixel_bytes);

/* Emit an explicit MPO/occlusion/reset marker entry (never blocks). */
bool st_ring_emit_occlusion(st_ring_t *r,
                            int64_t    qpc_tick,
                            uint64_t   frame_seq,
                            uint16_t   x,
                            uint16_t   y,
                            uint16_t   w,
                            uint16_t   h,
                            uint32_t   occlusion_flags,
                            bool       invalidate_hashes);

/* Diff a full BGRA frame into 64x64 dirty tiles and push up to max_dirty_rects
 * (0 = no cap). Un-emitted dirty tiles remain un-updated for progressive catch-up. */
bool st_ring_ingest_frame(st_ring_t          *r,
                          const uint8_t      *bgra_pixels,
                          uint32_t            width,
                          uint32_t            height,
                          uint32_t            stride_bytes,
                          int64_t             qpc_tick,
                          uint64_t            frame_seq,
                          uint32_t            max_dirty_rects,
                          bool                emit_pixels,
                          st_dirty_rect_t    *out_rects,
                          size_t              out_rects_cap,
                          st_ingest_result_t *out_result);

/* Zero-copy peek of oldest logical entry. Returns false if empty. */
bool st_ring_peek(const st_ring_t    *r,
                  st_entry_header_t  *out_hdr,
                  const uint8_t     **out_payload);

/* Pop oldest logical entry. Pass out_payload=NULL to discard payload bytes. */
bool st_ring_pop(st_ring_t         *r,
                 st_entry_header_t *out_hdr,
                 uint8_t           *out_payload,
                 size_t             out_payload_cap);

size_t st_ring_default_static_bytes(void);

/* Optional Win32 GDI screen-capture helper (BitBlt + DIBSection, -lgdi32). */
typedef struct {
    void     *hdc_screen;
    void     *hdc_mem;
    void     *hbmp;
    void     *hbmp_old;
    uint8_t  *dib_bits;
    uint32_t  width;
    uint32_t  height;
    uint32_t  stride_bytes;
    size_t    frame_bytes;
    bool      initialized;
} st_gdi_capture_t;

bool st_gdi_init(st_gdi_capture_t *cap,
                 uint32_t          width,
                 uint32_t          height,
                 size_t            max_bytes);
bool st_gdi_grab(st_gdi_capture_t *cap,
                 int               src_x,
                 int               src_y,
                 uint8_t          *dst_buf,
                 size_t            dst_cap);
/* Scale the primary desktop into the capture buffer for bounded model input. */
bool st_gdi_grab_desktop(st_gdi_capture_t *cap, uint8_t *dst_buf, size_t dst_cap);
void st_gdi_shutdown(st_gdi_capture_t *cap);

/* ========================================================================= */
/* APL: Dual-Clock Action-Perception Ledger (Ticket TKT-012)                 */
/* QPC monotonic clock ONLY; < 1 ms stale-epoch invalidation lookup.         */
/* ========================================================================= */

#define APL_DEFAULT_CAPACITY 256u
#define APL_DEFAULT_MAX_AGE_MS 2000

typedef enum {
    APL_FLAG_NONE        = 0u,
    APL_FLAG_FRAME_SYNC  = (1u << 0),
    APL_FLAG_AUDIO_SYNC  = (1u << 1),
    APL_FLAG_INTENT_OPEN = (1u << 2),
    APL_FLAG_INVALIDATED = (1u << 3),
    APL_FLAG_OCCLUDED    = (1u << 4)
} apl_flags_t;

typedef struct {
    int64_t  qpc_tick;   /* QPC monotonic tick ONLY (never wall-clock) */
    uint64_t frame_seq;  /* correlated ST-Ring frame sequence          */
    int64_t  audio_qpc;  /* aligned audio QPC tick (0 if visual-only)  */
    uint64_t intent_id;  /* correlated intent identifier               */
    int64_t  epoch;      /* control epoch when entry was recorded      */
    uint32_t flags;      /* apl_flags_t bitmask                        */
    uint32_t reserved;
} apl_entry_t;

typedef struct {
    apl_entry_t *entries;
    size_t       capacity;
    size_t       head;
    size_t       count;
    int64_t      qpc_freq;
    int64_t      last_qpc;
    int64_t      last_audio_qpc;
    int64_t      current_epoch;
    uint64_t     rejected_qpc;
    uint64_t     dropped_total;
    bool         has_last_qpc;
    bool         has_last_audio_qpc;
} apl_ledger_t;

/* QPC monotonic clock helpers (never wall-clock). */
int64_t apl_qpc_freq(void);
int64_t apl_qpc_now(void);

/* Initialize ledger with caller-supplied or default static array. */
bool apl_init(apl_ledger_t *apl,
              apl_entry_t  *backing,
              size_t        capacity,
              int64_t       qpc_freq,
              int64_t       initial_epoch);
bool apl_init_default(apl_ledger_t *apl, int64_t qpc_freq, int64_t initial_epoch);
void apl_reset(apl_ledger_t *apl, int64_t initial_epoch);

/* Append entry enforcing monotonic non-decreasing QPC ticks (drop-oldest on full). */
bool apl_record(apl_ledger_t *apl, const apl_entry_t *entry);

/* O(1) strictly monotonic epoch bump (rejects new_epoch <= current_epoch). */
bool apl_invalidate_epoch(apl_ledger_t *apl, int64_t new_epoch);

/* Find most recent entry matching intent_id (scans newest -> oldest). */
bool apl_find_intent(const apl_ledger_t *apl,
                     uint64_t            intent_id,
                     apl_entry_t        *out_entry);

/* Fail-closed < 1 ms intent validity check against ledger epoch, optional
 * sg_control_state_t (kill_active / human_preempt / epoch), flags, and QPC age.
 * max_age_ms <= 0 defaults to APL_DEFAULT_MAX_AGE_MS (2000 ms). */
bool apl_is_intent_valid(const apl_ledger_t       *apl,
                         const sg_control_state_t *st,
                         uint64_t                  intent_id,
                         int64_t                   now_qpc,
                         int64_t                   max_age_ms);

size_t apl_default_static_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_PERCEPTION_H */
