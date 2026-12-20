#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <string.h>

#include "perception.h"

/* Compile-time layout invariants (strict 8-byte alignment, compact headers). */
_Static_assert(sizeof(st_entry_header_t) == 48u, "st_entry_header_t must be 48 bytes");
_Static_assert((sizeof(st_entry_header_t) % 8u) == 0u, "st_entry_header_t 8-byte aligned");
_Static_assert(sizeof(apl_entry_t) == 48u, "apl_entry_t must be 48 bytes");
_Static_assert((ST_DEFAULT_MAX_TILES % 64u) == 0u, "ST_DEFAULT_MAX_TILES multiple of 64");

/* Module-static zero-heap default backing storage. */
static _Alignas(8) uint8_t     g_st_default_buf[ST_DEFAULT_RING_BYTES];
static uint64_t                g_st_default_hashes[ST_DEFAULT_MAX_TILES];
static apl_entry_t             g_apl_default_entries[APL_DEFAULT_CAPACITY];

static size_t align_up_8(size_t n, bool *overflow)
{
    if (n > (SIZE_MAX - 7u)) {
        *overflow = true;
        return 0u;
    }
    return (n + 7u) & ~(size_t)7u;
}

static bool st_tile_is_valid(const st_ring_t *r, size_t idx)
{
    if (idx >= ST_DEFAULT_MAX_TILES) return false;
    return (r->valid_bits[idx >> 6] & (1ULL << (idx & 63u))) != 0ULL;
}

static void st_tile_set_valid(st_ring_t *r, size_t idx)
{
    if (idx >= ST_DEFAULT_MAX_TILES) return;
    r->valid_bits[idx >> 6] |= (1ULL << (idx & 63u));
}

static void st_valid_clear_all(st_ring_t *r)
{
    memset(r->valid_bits, 0, sizeof(r->valid_bits));
}

static void st_read_hdr(const st_ring_t *r, size_t offset, st_entry_header_t *out)
{
    memcpy(out, r->buf + offset, sizeof(*out));
}

static void st_write_hdr(st_ring_t *r, size_t offset, const st_entry_header_t *hdr)
{
    memcpy(r->buf + offset, hdr, sizeof(*hdr));
}

/* Drop oldest entry (skipping any wrap-pad sentinel first). */
static bool st_drop_oldest_one(st_ring_t *r)
{
    st_entry_header_t hdr;
    size_t step;

    for (;;) {
        if (r->used_bytes == 0u || r->count == 0u) {
            r->head = 0u;
            r->tail = 0u;
            r->used_bytes = 0u;
            r->payload_bytes = 0u;
            r->count = 0u;
            return false;
        }
        if (r->tail + sizeof(hdr) > r->cap_bytes) {
            /* Defensive invariant recovery (unreachable on valid state). */
            r->head = 0u;
            r->tail = 0u;
            r->used_bytes = 0u;
            r->payload_bytes = 0u;
            r->count = 0u;
            return false;
        }
        st_read_hdr(r, r->tail, &hdr);
        if (hdr.kind == ST_ENTRY_WRAP_PAD) {
            size_t pad = r->cap_bytes - r->tail;
            if (pad > r->used_bytes) {
                r->head = 0u;
                r->tail = 0u;
                r->used_bytes = 0u;
                r->payload_bytes = 0u;
                r->count = 0u;
                return false;
            }
            r->tail = 0u;
            r->used_bytes -= pad;
            continue;
        }

        step = (size_t)hdr.total_bytes;
        if (step < sizeof(hdr) || step > r->used_bytes || r->tail + step > r->cap_bytes) {
            r->head = 0u;
            r->tail = 0u;
            r->used_bytes = 0u;
            r->payload_bytes = 0u;
            r->count = 0u;
            return false;
        }
        r->tail += step;
        if (r->tail == r->cap_bytes) r->tail = 0u;
        r->used_bytes -= step;
        if ((size_t)hdr.payload_bytes <= r->payload_bytes) {
            r->payload_bytes -= (size_t)hdr.payload_bytes;
        } else {
            r->payload_bytes = 0u;
        }
        r->count -= 1u;
        r->dropped_total += 1ULL;
        r->dropped_bytes += (uint64_t)step;
        if (r->count == 0u || r->used_bytes == 0u) {
            r->head = 0u;
            r->tail = 0u;
            r->used_bytes = 0u;
            r->payload_bytes = 0u;
        }
        return true;
    }
}

/* Reserve a contiguous slot in the byte-capped ring, dropping oldest as needed.
 * Returns pointer to payload area (NULL only if payload_len > 0 isn't needed).
 * Returns false only if entry itself exceeds cap_bytes or ring is invalid. */
static bool st_reserve_slot(st_ring_t         *r,
                            st_entry_header_t *hdr_inout,
                            size_t             payload_len,
                            uint8_t          **out_payload_ptr)
{
    bool overflow = false;
    size_t aligned_payload;
    size_t entry_total;
    size_t stored_total;
    size_t write_off;

    if (out_payload_ptr) *out_payload_ptr = NULL;
    if (!r || !r->buf || !hdr_inout || r->cap_bytes < sizeof(st_entry_header_t)) {
        return false;
    }

    aligned_payload = align_up_8(payload_len, &overflow);
    if (overflow || aligned_payload > (SIZE_MAX - sizeof(st_entry_header_t))) {
        return false;
    }
    entry_total = sizeof(st_entry_header_t) + aligned_payload;
    if (entry_total > r->cap_bytes || entry_total > (size_t)0xFFFFFFFFu) {
        return false;
    }

    if (r->max_entries > 0u) {
        while (r->count >= r->max_entries) {
            if (!st_drop_oldest_one(r)) break;
        }
    }

    for (;;) {
        if (r->used_bytes == 0u || r->count == 0u) {
            r->head = 0u;
            r->tail = 0u;
            r->used_bytes = 0u;
            r->payload_bytes = 0u;
            write_off = 0u;
            {
                size_t rem = r->cap_bytes - entry_total;
                if (rem > 0u && rem < sizeof(st_entry_header_t)) {
                    stored_total = r->cap_bytes;
                    r->head = 0u;
                } else {
                    stored_total = entry_total;
                    r->head = (entry_total == r->cap_bytes) ? 0u : entry_total;
                }
            }
            break;
        }

        if (r->used_bytes < r->cap_bytes && r->head >= r->tail) {
            size_t avail_end = r->cap_bytes - r->head;
            if (avail_end >= entry_total) {
                size_t rem = avail_end - entry_total;
                write_off = r->head;
                if (rem == 0u) {
                    stored_total = entry_total;
                    r->head = 0u;
                } else if (rem < sizeof(st_entry_header_t)) {
                    /* Fold tiny trailing slack (< header size) into this entry. */
                    stored_total = avail_end;
                    r->head = 0u;
                } else {
                    stored_total = entry_total;
                    r->head += entry_total;
                }
                break;
            } else {
                /* Write wrap sentinel at tail end (avail_end >= sizeof(hdr)). */
                st_entry_header_t pad;
                if (avail_end < sizeof(pad)) {
                    if (!st_drop_oldest_one(r)) return false;
                    continue;
                }
                memset(&pad, 0, sizeof(pad));
                pad.kind = (uint16_t)ST_ENTRY_WRAP_PAD;
                pad.total_bytes = (uint32_t)avail_end;
                st_write_hdr(r, r->head, &pad);
                r->used_bytes += avail_end;
                r->head = 0u;
                continue;
            }
        }

        {
            size_t avail_mid = (r->used_bytes >= r->cap_bytes) ? 0u : (r->tail - r->head);
            if (avail_mid >= entry_total) {
                write_off = r->head;
                stored_total = entry_total;
                r->head += entry_total;
                break;
            }
        }

        if (!st_drop_oldest_one(r)) return false;
    }

    hdr_inout->total_bytes = (uint32_t)stored_total;
    hdr_inout->payload_bytes = (uint32_t)payload_len;
    st_write_hdr(r, write_off, hdr_inout);

    /* Zero any alignment padding bytes at the end of the payload. */
    if (aligned_payload > payload_len) {
        memset(r->buf + write_off + sizeof(st_entry_header_t) + payload_len,
               0, aligned_payload - payload_len);
    }

    r->used_bytes += stored_total;
    r->payload_bytes += payload_len;
    r->count += 1u;
    r->pushed_total += 1ULL;

    if (out_payload_ptr && payload_len > 0u) {
        *out_payload_ptr = r->buf + write_off + sizeof(st_entry_header_t);
    }
    return true;
}

bool st_ring_init(st_ring_t *r,
                  uint8_t   *backing_buf,
                  size_t     backing_cap,
                  uint64_t  *hash_buf,
                  size_t     hash_cap,
                  uint32_t   max_entries)
{
    size_t aligned_cap;
    if (!r || !backing_buf) return false;
    aligned_cap = backing_cap & ~(size_t)7u;
    if (aligned_cap < sizeof(st_entry_header_t)) return false;
    if (hash_cap > 0u && !hash_buf) return false;
    if (hash_cap > ST_DEFAULT_MAX_TILES) {
        hash_cap = ST_DEFAULT_MAX_TILES;
    }

    memset(r, 0, sizeof(*r));
    r->buf = backing_buf;
    r->cap_bytes = aligned_cap;
    r->max_entries = max_entries;
    r->prev_hashes = hash_buf;
    r->prev_hash_cap = hash_cap;
    return true;
}

bool st_ring_init_default(st_ring_t *r, uint32_t max_entries)
{
    return st_ring_init(r,
                        g_st_default_buf,
                        sizeof(g_st_default_buf),
                        g_st_default_hashes,
                        ST_DEFAULT_MAX_TILES,
                        max_entries);
}

void st_ring_reset(st_ring_t *r)
{
    if (!r) return;
    r->head = 0u;
    r->tail = 0u;
    r->used_bytes = 0u;
    r->payload_bytes = 0u;
    r->count = 0u;
    r->pushed_total = 0ULL;
    r->dropped_total = 0ULL;
    r->dropped_bytes = 0ULL;
    r->grid_cols = 0u;
    r->grid_rows = 0u;
    r->frame_width = 0u;
    r->frame_height = 0u;
    r->hashes_valid = false;
    st_valid_clear_all(r);
}

uint64_t st_hash_tile_bgra(const uint8_t *frame,
                           uint32_t       stride_bytes,
                           uint32_t       x,
                           uint32_t       y,
                           uint32_t       w,
                           uint32_t       h)
{
    const uint64_t fnv_prime = 1099511628211ULL;
    uint64_t hash = 14695981039346656037ULL;
    uint32_t row;

    if (!frame || w == 0u || h == 0u) return 0ULL;

    /* Bind dimensions into seed so partial edge tiles never collide. */
    hash ^= ((uint64_t)w << 32) | (uint64_t)h;
    hash *= fnv_prime;

    for (row = 0u; row < h; ++row) {
        size_t row_off = (size_t)(y + row) * (size_t)stride_bytes + (size_t)x * 4u;
        const uint8_t *p = frame + row_off;
        size_t row_bytes = (size_t)w * 4u;
        size_t i = 0u;

        while (i + 8u <= row_bytes) {
            uint64_t word;
            memcpy(&word, p + i, sizeof(word));
            hash ^= word;
            hash *= fnv_prime;
            i += 8u;
        }
        while (i < row_bytes) {
            hash ^= (uint64_t)p[i];
            hash *= fnv_prime;
            ++i;
        }
    }

    /* Final avalanche mix (splitmix-style) for strong bit dispersion. */
    hash ^= hash >> 33;
    hash *= 0xff51afd7ed558ccdULL;
    hash ^= hash >> 33;
    hash *= 0xc4ceb9fe1a85ec53ULL;
    hash ^= hash >> 33;
    return hash;
}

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
                       uint32_t       pixel_bytes)
{
    st_entry_header_t hdr;
    uint8_t *dst = NULL;

    if (!r || w == 0u || h == 0u || w > ST_TILE_SIZE || h > ST_TILE_SIZE) {
        return false;
    }
    if (bgra_pixels != NULL) {
        uint32_t expected = (uint32_t)w * (uint32_t)h * 4u;
        if (pixel_bytes != expected) return false;
    } else if (pixel_bytes != 0u) {
        return false;
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.frame_seq = frame_seq;
    hdr.qpc_tick = qpc_tick;
    hdr.tile_hash = tile_hash;
    hdr.flags = flags;
    hdr.kind = (uint16_t)ST_ENTRY_DIRTY_TILE;
    hdr.x = x;
    hdr.y = y;
    hdr.w = w;
    hdr.h = h;

    if (!st_reserve_slot(r, &hdr, (size_t)pixel_bytes, &dst)) {
        return false;
    }
    if (bgra_pixels != NULL && pixel_bytes > 0u && dst != NULL) {
        memcpy(dst, bgra_pixels, (size_t)pixel_bytes);
    }
    return true;
}

bool st_ring_emit_occlusion(st_ring_t *r,
                            int64_t    qpc_tick,
                            uint64_t   frame_seq,
                            uint16_t   x,
                            uint16_t   y,
                            uint16_t   w,
                            uint16_t   h,
                            uint32_t   occlusion_flags,
                            bool       invalidate_hashes)
{
    st_entry_header_t hdr;

    if (!r) return false;

    memset(&hdr, 0, sizeof(hdr));
    hdr.frame_seq = frame_seq;
    hdr.qpc_tick = qpc_tick;
    hdr.flags = occlusion_flags;
    hdr.kind = (uint16_t)ST_ENTRY_OCCLUSION;
    hdr.x = x;
    hdr.y = y;
    hdr.w = w;
    hdr.h = h;

    if (!st_reserve_slot(r, &hdr, 0u, NULL)) {
        return false;
    }
    if (invalidate_hashes) {
        r->hashes_valid = false;
        st_valid_clear_all(r);
    }
    return true;
}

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
                          st_ingest_result_t *out_result)
{
    uint32_t cols, rows, ty, tx;
    uint32_t total_tiles;
    uint64_t drops_before;
    st_ingest_result_t res;

    memset(&res, 0, sizeof(res));
    if (!r || !r->buf || !r->prev_hashes || !bgra_pixels) return false;
    if (width == 0u || height == 0u ||
        width > ST_MAX_FRAME_WIDTH || height > ST_MAX_FRAME_HEIGHT) {
        return false;
    }
    if ((uint64_t)stride_bytes < (uint64_t)width * 4ULL) return false;

    cols = (width + ST_TILE_SIZE - 1u) / ST_TILE_SIZE;
    rows = (height + ST_TILE_SIZE - 1u) / ST_TILE_SIZE;
    if ((uint64_t)cols * (uint64_t)rows > (uint64_t)r->prev_hash_cap) return false;
    total_tiles = cols * rows;

    drops_before = r->dropped_total;
    res.tiles_total = total_tiles;

    if (!r->hashes_valid) {
        res.first_frame = (r->frame_width == 0u && r->frame_height == 0u);
    }
    if (r->frame_width != 0u && (r->frame_width != width || r->frame_height != height)) {
        res.resolution_changed = true;
        st_valid_clear_all(r);
        r->hashes_valid = false;
        if (st_ring_emit_occlusion(r,
                                   qpc_tick,
                                   frame_seq,
                                   0u,
                                   0u,
                                   (uint16_t)width,
                                   (uint16_t)height,
                                   ST_OCCL_RES_CHANGE,
                                   true)) {
            res.entries_pushed += 1u;
        }
    }

    r->frame_width = width;
    r->frame_height = height;
    r->grid_cols = cols;
    r->grid_rows = rows;

    for (ty = 0u; ty < rows; ++ty) {
        uint32_t py = ty * ST_TILE_SIZE;
        uint32_t th = height - py;
        if (th > ST_TILE_SIZE) th = ST_TILE_SIZE;

        for (tx = 0u; tx < cols; ++tx) {
            uint32_t px = tx * ST_TILE_SIZE;
            uint32_t tw = width - px;
            size_t idx = (size_t)ty * (size_t)cols + (size_t)tx;
            uint64_t h;
            bool dirty;

            if (tw > ST_TILE_SIZE) tw = ST_TILE_SIZE;
            h = st_hash_tile_bgra(bgra_pixels, stride_bytes, px, py, tw, th);
            dirty = (!st_tile_is_valid(r, idx) || r->prev_hashes[idx] != h);

            if (!dirty) continue;
            res.tiles_dirty += 1u;

            if (max_dirty_rects > 0u && res.rects_emitted >= max_dirty_rects) {
                /* Leave tile un-updated so the next tick emits it cleanly. */
                continue;
            }

            {
                st_entry_header_t hdr;
                uint8_t *dst = NULL;
                size_t pbytes = emit_pixels ? ((size_t)tw * (size_t)th * 4u) : 0u;

                memset(&hdr, 0, sizeof(hdr));
                hdr.frame_seq = frame_seq;
                hdr.qpc_tick = qpc_tick;
                hdr.tile_hash = h;
                hdr.kind = (uint16_t)ST_ENTRY_DIRTY_TILE;
                hdr.x = (uint16_t)px;
                hdr.y = (uint16_t)py;
                hdr.w = (uint16_t)tw;
                hdr.h = (uint16_t)th;

                if (!st_reserve_slot(r, &hdr, pbytes, &dst)) {
                    return false;
                }
                if (emit_pixels && dst != NULL) {
                    uint32_t row;
                    size_t row_bytes = (size_t)tw * 4u;
                    for (row = 0u; row < th; ++row) {
                        const uint8_t *src = bgra_pixels +
                                             (size_t)(py + row) * (size_t)stride_bytes +
                                             (size_t)px * 4u;
                        memcpy(dst + (size_t)row * row_bytes, src, row_bytes);
                    }
                }
            }

            r->prev_hashes[idx] = h;
            st_tile_set_valid(r, idx);

            if (out_rects && (size_t)res.rects_emitted < out_rects_cap) {
                out_rects[res.rects_emitted].x = (uint16_t)px;
                out_rects[res.rects_emitted].y = (uint16_t)py;
                out_rects[res.rects_emitted].w = (uint16_t)tw;
                out_rects[res.rects_emitted].h = (uint16_t)th;
                out_rects[res.rects_emitted].tile_hash = h;
            }
            res.rects_emitted += 1u;
            res.entries_pushed += 1u;
        }
    }

    r->hashes_valid = true;
    res.entries_dropped = (uint32_t)(r->dropped_total - drops_before);
    if (out_result) *out_result = res;
    return true;
}

bool st_ring_peek(const st_ring_t    *r,
                  st_entry_header_t  *out_hdr,
                  const uint8_t     **out_payload)
{
    size_t pos;
    st_entry_header_t hdr;

    if (out_payload) *out_payload = NULL;
    if (!r || !r->buf || r->count == 0u || r->used_bytes == 0u) return false;

    pos = r->tail;
    for (;;) {
        if (pos + sizeof(hdr) > r->cap_bytes) return false;
        st_read_hdr(r, pos, &hdr);
        if (hdr.kind == ST_ENTRY_WRAP_PAD) {
            if (pos == 0u) return false;
            pos = 0u;
            continue;
        }
        break;
    }

    if (out_hdr) *out_hdr = hdr;
    if (out_payload && hdr.payload_bytes > 0u) {
        if (pos + sizeof(hdr) + (size_t)hdr.payload_bytes > r->cap_bytes) return false;
        *out_payload = r->buf + pos + sizeof(hdr);
    }
    return true;
}

bool st_ring_pop(st_ring_t         *r,
                 st_entry_header_t *out_hdr,
                 uint8_t           *out_payload,
                 size_t             out_payload_cap)
{
    st_entry_header_t hdr;
    size_t step;

    if (!r || !r->buf || r->count == 0u || r->used_bytes == 0u) return false;

    for (;;) {
        if (r->tail + sizeof(hdr) > r->cap_bytes) return false;
        st_read_hdr(r, r->tail, &hdr);
        if (hdr.kind == ST_ENTRY_WRAP_PAD) {
            size_t pad = r->cap_bytes - r->tail;
            if (pad > r->used_bytes) return false;
            r->tail = 0u;
            r->used_bytes -= pad;
            continue;
        }
        break;
    }

    step = (size_t)hdr.total_bytes;
    if (step < sizeof(hdr) || step > r->used_bytes || r->tail + step > r->cap_bytes) {
        return false;
    }
    if (out_hdr) *out_hdr = hdr;
    if (out_payload != NULL && hdr.payload_bytes > 0u) {
        if (out_payload_cap < (size_t)hdr.payload_bytes) {
            return false;
        }
        if (sizeof(hdr) + (size_t)hdr.payload_bytes > step) return false;
        memcpy(out_payload, r->buf + r->tail + sizeof(hdr), (size_t)hdr.payload_bytes);
    }

    r->tail += step;
    if (r->tail == r->cap_bytes) r->tail = 0u;
    r->used_bytes -= step;
    if ((size_t)hdr.payload_bytes <= r->payload_bytes) {
        r->payload_bytes -= (size_t)hdr.payload_bytes;
    } else {
        r->payload_bytes = 0u;
    }
    r->count -= 1u;
    if (r->count == 0u || r->used_bytes == 0u) {
        r->head = 0u;
        r->tail = 0u;
        r->used_bytes = 0u;
        r->payload_bytes = 0u;
    }
    return true;
}

size_t st_ring_default_static_bytes(void)
{
    return sizeof(g_st_default_buf) + sizeof(g_st_default_hashes);
}

/* ========================================================================= */
/* Optional Win32 GDI screen-capture helper (BitBlt + DIBSection, -lgdi32)   */
/* ========================================================================= */

bool st_gdi_init(st_gdi_capture_t *cap,
                 uint32_t          width,
                 uint32_t          height,
                 size_t            max_bytes)
{
    BITMAPINFO bmi;
    HDC hdc_screen = NULL;
    HDC hdc_mem = NULL;
    HBITMAP hbmp = NULL;
    HGDIOBJ old_obj = NULL;
    void *bits = NULL;
    uint64_t stride64;
    uint64_t total64;

    if (!cap) return false;
    memset(cap, 0, sizeof(*cap));

    if (width == 0u || height == 0u ||
        width > ST_MAX_FRAME_WIDTH || height > ST_MAX_FRAME_HEIGHT) {
        return false;
    }
    stride64 = (uint64_t)width * 4ULL;
    total64 = stride64 * (uint64_t)height;
    if (max_bytes > 0u && total64 > (uint64_t)max_bytes) return false;

    hdc_screen = GetDC(NULL);
    if (!hdc_screen) return false;

    hdc_mem = CreateCompatibleDC(hdc_screen);
    if (!hdc_mem) {
        ReleaseDC(NULL, hdc_screen);
        return false;
    }

    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)width;
    bmi.bmiHeader.biHeight = -(LONG)height; /* top-down BGRA */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    hbmp = CreateDIBSection(hdc_mem, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        DeleteDC(hdc_mem);
        ReleaseDC(NULL, hdc_screen);
        return false;
    }

    old_obj = SelectObject(hdc_mem, hbmp);
    if (!old_obj || old_obj == HGDI_ERROR) {
        DeleteObject(hbmp);
        DeleteDC(hdc_mem);
        ReleaseDC(NULL, hdc_screen);
        return false;
    }

    cap->hdc_screen = (void *)hdc_screen;
    cap->hdc_mem = (void *)hdc_mem;
    cap->hbmp = (void *)hbmp;
    cap->hbmp_old = (void *)old_obj;
    cap->dib_bits = (uint8_t *)bits;
    cap->width = width;
    cap->height = height;
    cap->stride_bytes = (uint32_t)stride64;
    cap->frame_bytes = (size_t)total64;
    cap->initialized = true;
    return true;
}

bool st_gdi_grab(st_gdi_capture_t *cap,
                 int               src_x,
                 int               src_y,
                 uint8_t          *dst_buf,
                 size_t            dst_cap)
{
    if (!cap || !cap->initialized || !cap->hdc_mem || !cap->hdc_screen || !cap->dib_bits) {
        return false;
    }
    if (dst_buf != NULL && dst_cap < cap->frame_bytes) return false;

    if (!BitBlt((HDC)cap->hdc_mem, 0, 0, (int)cap->width, (int)cap->height,
                (HDC)cap->hdc_screen, src_x, src_y, SRCCOPY | CAPTUREBLT)) {
        return false;
    }
    if (dst_buf != NULL) {
        memcpy(dst_buf, cap->dib_bits, cap->frame_bytes);
    }
    return true;
}

bool st_gdi_grab_desktop(st_gdi_capture_t *cap, uint8_t *dst_buf, size_t dst_cap)
{
    HDC screen, memory;
    int width, height;
    if (!cap || !cap->initialized || !cap->hdc_screen || !cap->hdc_mem ||
        !cap->dib_bits || !dst_buf || dst_cap < cap->frame_bytes) return false;
    screen = (HDC)cap->hdc_screen;
    memory = (HDC)cap->hdc_mem;
    width = GetSystemMetrics(SM_CXSCREEN);
    height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0) return false;
    SetStretchBltMode(memory, COLORONCOLOR);
    if (!StretchBlt(memory, 0, 0, (int)cap->width, (int)cap->height,
                    screen, 0, 0, width, height, SRCCOPY | CAPTUREBLT)) return false;
    GdiFlush();
    memcpy(dst_buf, cap->dib_bits, cap->frame_bytes);
    return true;
}

void st_gdi_shutdown(st_gdi_capture_t *cap)
{
    if (!cap) return;
    if (cap->hdc_mem && cap->hbmp_old) {
        SelectObject((HDC)cap->hdc_mem, (HGDIOBJ)cap->hbmp_old);
    }
    if (cap->hbmp) DeleteObject((HGDIOBJ)cap->hbmp);
    if (cap->hdc_mem) DeleteDC((HDC)cap->hdc_mem);
    if (cap->hdc_screen) ReleaseDC(NULL, (HDC)cap->hdc_screen);
    memset(cap, 0, sizeof(*cap));
}

/* ========================================================================= */
/* APL: Dual-Clock Action-Perception Ledger (Ticket TKT-012)                 */
/* ========================================================================= */

int64_t apl_qpc_freq(void)
{
    LARGE_INTEGER f;
    if (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0) return 0;
    return (int64_t)f.QuadPart;
}

int64_t apl_qpc_now(void)
{
    LARGE_INTEGER c;
    if (!QueryPerformanceCounter(&c) || c.QuadPart <= 0) return 0;
    return (int64_t)c.QuadPart;
}

bool apl_init(apl_ledger_t *apl,
              apl_entry_t  *backing,
              size_t        capacity,
              int64_t       qpc_freq,
              int64_t       initial_epoch)
{
    if (!apl || !backing || capacity == 0u || qpc_freq <= 0) return false;
    memset(apl, 0, sizeof(*apl));
    apl->entries = backing;
    apl->capacity = capacity;
    apl->qpc_freq = qpc_freq;
    apl->current_epoch = initial_epoch;
    return true;
}

bool apl_init_default(apl_ledger_t *apl, int64_t qpc_freq, int64_t initial_epoch)
{
    return apl_init(apl,
                    g_apl_default_entries,
                    APL_DEFAULT_CAPACITY,
                    qpc_freq,
                    initial_epoch);
}

void apl_reset(apl_ledger_t *apl, int64_t initial_epoch)
{
    if (!apl) return;
    apl->head = 0u;
    apl->count = 0u;
    apl->last_qpc = 0;
    apl->last_audio_qpc = 0;
    apl->current_epoch = initial_epoch;
    apl->rejected_qpc = 0ULL;
    apl->dropped_total = 0ULL;
    apl->has_last_qpc = false;
    apl->has_last_audio_qpc = false;
}

bool apl_record(apl_ledger_t *apl, const apl_entry_t *entry)
{
    if (!apl || !apl->entries || apl->capacity == 0u || !entry) return false;

    /* Reject non-positive or backwards QPC ticks (never wall-clock jumps). */
    if (entry->qpc_tick <= 0) {
        apl->rejected_qpc += 1ULL;
        return false;
    }
    if (apl->has_last_qpc && entry->qpc_tick < apl->last_qpc) {
        apl->rejected_qpc += 1ULL;
        return false;
    }
    if (entry->audio_qpc < 0) {
        apl->rejected_qpc += 1ULL;
        return false;
    }
    if (entry->audio_qpc > 0 && apl->has_last_audio_qpc &&
        entry->audio_qpc < apl->last_audio_qpc) {
        apl->rejected_qpc += 1ULL;
        return false;
    }

    if (apl->count == apl->capacity) {
        apl->dropped_total += 1ULL;
    } else {
        apl->count += 1u;
    }

    apl->entries[apl->head] = *entry;
    apl->entries[apl->head].reserved = 0u;
    apl->head = (apl->head + 1u) % apl->capacity;

    apl->last_qpc = entry->qpc_tick;
    apl->has_last_qpc = true;
    if (entry->audio_qpc > 0) {
        apl->last_audio_qpc = entry->audio_qpc;
        apl->has_last_audio_qpc = true;
    }
    if (entry->epoch > apl->current_epoch) {
        apl->current_epoch = entry->epoch;
    }
    return true;
}

bool apl_invalidate_epoch(apl_ledger_t *apl, int64_t new_epoch)
{
    if (!apl || new_epoch <= apl->current_epoch) return false;
    apl->current_epoch = new_epoch;
    return true;
}

bool apl_find_intent(const apl_ledger_t *apl,
                     uint64_t            intent_id,
                     apl_entry_t        *out_entry)
{
    size_t i;
    if (!apl || !apl->entries || apl->capacity == 0u || intent_id == 0ULL) {
        return false;
    }
    for (i = 0u; i < apl->count; ++i) {
        size_t idx = (apl->head + apl->capacity - 1u - i) % apl->capacity;
        if (apl->entries[idx].intent_id == intent_id) {
            if (out_entry) *out_entry = apl->entries[idx];
            return true;
        }
    }
    return false;
}

bool apl_is_intent_valid(const apl_ledger_t       *apl,
                         const sg_control_state_t *st,
                         uint64_t                  intent_id,
                         int64_t                   now_qpc,
                         int64_t                   max_age_ms)
{
    apl_entry_t entry;
    int64_t limit_ms;
    uint64_t diff;
    double age_ms;

    if (!apl || !apl->entries || apl->capacity == 0u || apl->qpc_freq <= 0) {
        return false;
    }
    if (intent_id == 0ULL || now_qpc <= 0) return false;
    if (apl->has_last_qpc && now_qpc < apl->last_qpc) return false;

    if (st != NULL) {
        if (st->kill_active != 0 || st->human_preempt != 0) return false;
    }

    if (!apl_find_intent(apl, intent_id, &entry)) return false;
    if ((entry.flags & (APL_FLAG_INVALIDATED | APL_FLAG_OCCLUDED)) != 0u) {
        return false;
    }
    if (entry.epoch != apl->current_epoch) return false;
    if (st != NULL && entry.epoch != st->epoch) return false;
    if (now_qpc < entry.qpc_tick) return false;

    limit_ms = (max_age_ms > 0) ? max_age_ms : APL_DEFAULT_MAX_AGE_MS;
    diff = (uint64_t)now_qpc - (uint64_t)entry.qpc_tick;
    age_ms = ((double)diff * 1000.0) / (double)apl->qpc_freq;
    if (age_ms > (double)limit_ms) return false;

    return true;
}

size_t apl_default_static_bytes(void)
{
    return sizeof(g_apl_default_entries);
}
