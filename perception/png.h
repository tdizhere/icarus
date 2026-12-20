#ifndef SKYDIVE_PNG_H
#define SKYDIVE_PNG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* Bounded BGRA -> PNG screen-frame encoder (Windows Imaging Component)      */
/* Zero explicit heap allocation: the caller owns the BGRA source buffer and */
/* the fixed-capacity output buffer; all scratch storage is module-static.   */
/* The encode stream is a bounded custom IStream, so an undersized output    */
/* buffer can never overflow. Fail-closed: a partial encode never succeeds.  */
/* ========================================================================= */

#define PNG_MAX_FRAME_WIDTH    3840u
#define PNG_MAX_FRAME_HEIGHT   2160u
#define PNG_MIN_OUTPUT_BYTES   64u                   /* below any valid PNG  */
#define PNG_MAX_OUTPUT_BYTES   (32u * 1024u * 1024u) /* hard output ceiling  */

typedef enum {
    PNG_OK                   = 0,
    PNG_ERR_INVALID_ARG      = 1, /* NULL source/out/out_len                   */
    PNG_ERR_DIMENSIONS       = 2, /* 0 or > PNG_MAX_FRAME_{WIDTH,HEIGHT}       */
    PNG_ERR_STRIDE           = 3, /* stride_bytes < width * 4                  */
    PNG_ERR_OUTPUT_TOO_SMALL = 4, /* out_cap insufficient for the encoded PNG  */
    PNG_ERR_OUTPUT_TOO_LARGE = 5, /* out_cap > PNG_MAX_OUTPUT_BYTES            */
    PNG_ERR_BUSY             = 6, /* another encode owns the static scratch    */
    PNG_ERR_COM              = 7, /* CoInitializeEx failed                     */
    PNG_ERR_WIC              = 8, /* WIC factory/encoder/frame setup failed    */
    PNG_ERR_ENCODE           = 9  /* pixel write or commit failed              */
} png_status_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t  bit_depth;
    uint8_t  color_type;
    uint8_t  compression;
    uint8_t  filter;
    uint8_t  interlace;
} png_ihdr_t;

/* Encode a top-down BGRA frame into `out` (PNG color type 2, alpha dropped;
 * screen-capture alpha bytes are not meaningful). `stride_bytes` may include
 * row padding. On PNG_OK, *out_len is the exact PNG size (<= out_cap) and the
 * output is complete. On any error, *out_len is 0 and `out` must be discarded.
 * Calls are serialized by a non-blocking guard: a concurrent call returns
 * PNG_ERR_BUSY instead of blocking or sharing scratch. */
png_status_t png_encode_bgra(const uint8_t *bgra,
                             uint32_t       width,
                             uint32_t       height,
                             uint32_t       stride_bytes,
                             uint8_t       *out,
                             size_t         out_cap,
                             size_t        *out_len);

/* Conservative worst-case PNG size for the dimensions (0 = invalid dims).
 * Never exceeds PNG_MAX_OUTPUT_BYTES. */
size_t png_bound_bytes(uint32_t width, uint32_t height);

/* Module-static scratch footprint in bytes (zero heap). */
size_t png_static_bytes(void);

/* Structural validation helpers (no decode, no allocation). */
bool     png_has_signature(const uint8_t *png, size_t len);
bool     png_read_ihdr(const uint8_t *png, size_t len, png_ihdr_t *out);
uint32_t png_crc32(const uint8_t *data, size_t len);

const char *png_status_name(png_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_PNG_H */
