/*
 * test_png.c - deterministic test suite for the bounded WIC PNG encoder.
 * Covers signature/IHDR/chunk structure, exact-fit and overflow guards,
 * WIC-decode roundtrip on synthetic BGRA frames, argument validation, and
 * COM lifetime balance (fresh thread, repeat calls, caller-owned MTA).
 * Compiles under: gcc -Wall -Wextra -Werror -std=c11 -O2 -s
 *                 -Iperception perception/png.c tests/perception/test_png.c
 *                 -o test_png.exe -lwindowscodecs -lole32 -luuid
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "png.h"

#define OUT_CAP    (256u * 1024u)
#define OUT_GUARD  32u
#define DEC_CAP    (64u * 64u * 4u)

static uint8_t  g_out[OUT_CAP + 2u * OUT_GUARD];
static uint8_t  g_out_ref[OUT_CAP + 2u * OUT_GUARD];
static uint8_t  g_src[DEC_CAP];
static uint8_t  g_dec[DEC_CAP];
static uint32_t g_rng = 0x12345678u;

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

/* ------------------------------------------------------------------------- */
/* Synthetic fixtures & output guard helpers                                 */
/* ------------------------------------------------------------------------- */

static uint8_t rng_byte(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (uint8_t)(g_rng >> 24);
}

static void fill_gradient(uint8_t *buf, uint32_t w, uint32_t h)
{
    uint32_t x, y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            uint8_t *p = buf + ((size_t)y * (size_t)w + (size_t)x) * 4u;
            p[0] = (uint8_t)(x * 7u + y);       /* B */
            p[1] = (uint8_t)(y * 3u + 64u);     /* G */
            p[2] = (uint8_t)(x * 5u + y * 2u);  /* R */
            p[3] = 0u;                          /* A: GDI-style junk alpha */
        }
    }
}

static void fill_noise(uint8_t *buf, uint32_t w, uint32_t h)
{
    size_t i, n = (size_t)w * (size_t)h * 4u;
    for (i = 0u; i < n; ++i) buf[i] = rng_byte();
}

/* 0xA5 guards at both ends; 0x5A pattern over the whole payload region. */
static void prepare_out(uint8_t *buf)
{
    memset(buf, 0x5A, OUT_CAP + 2u * OUT_GUARD);
    memset(buf, 0xA5, OUT_GUARD);
    memset(buf + OUT_GUARD + OUT_CAP, 0xA5, OUT_GUARD);
}

static bool guards_intact(const uint8_t *buf)
{
    size_t i;
    for (i = 0u; i < OUT_GUARD; ++i) {
        if (buf[i] != 0xA5u) return false;
        if (buf[OUT_GUARD + OUT_CAP + i] != 0xA5u) return false;
    }
    return true;
}

/* Everything from offset `from` to the end of the payload must be untouched. */
static bool tail_untouched(const uint8_t *buf, size_t from)
{
    size_t i;
    if (from > OUT_CAP) return false;
    for (i = OUT_GUARD + from; i < OUT_GUARD + OUT_CAP; ++i) {
        if (buf[i] != 0x5Au) return false;
    }
    return guards_intact(buf);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Walk every chunk: first must be IHDR(13), >=1 IDAT, last IEND(0), CRCs OK. */
static bool png_structure_valid(const uint8_t *png, size_t len, bool require_idat)
{
    size_t pos = 8u;
    bool first = true;
    bool saw_idat = false;
    bool saw_iend = false;

    if (!png_has_signature(png, len)) return false;
    while (pos + 12u <= len) {
        uint32_t clen = rd_be32(png + pos);
        uint32_t stored, calc;
        const uint8_t *type = png + pos + 4u;

        if (clen > 0x7FFFFFFFu) return false;
        if ((size_t)clen > len - pos - 12u) return false;
        calc = png_crc32(type, 4u + (size_t)clen);
        stored = rd_be32(png + pos + 8u + (size_t)clen);
        if (stored != calc) return false;

        if (first) {
            if (clen != 13u || memcmp(type, "IHDR", 4u) != 0) return false;
            first = false;
        }
        if (memcmp(type, "IDAT", 4u) == 0) saw_idat = true;
        if (memcmp(type, "IEND", 4u) == 0) {
            if (clen != 0u || stored != 0xAE426082u) return false;
            saw_iend = true;
        }
        pos += 12u + (size_t)clen;
    }
    if (pos != len) return false;
    if (require_idat && !saw_idat) return false;
    return saw_idat && saw_iend;
}

/* ------------------------------------------------------------------------- */
/* Test-local WIC decoder (roundtrip oracle only; not part of the module)    */
/* ------------------------------------------------------------------------- */

static bool decode_png(const uint8_t *png, size_t len, uint32_t *out_w, uint32_t *out_h,
                       uint8_t *bgra, size_t bgra_cap)
{
    IWICImagingFactory     *factory = NULL;
    IWICStream             *stream = NULL;
    IWICBitmapDecoder      *decoder = NULL;
    IWICBitmapFrameDecode  *frame = NULL;
    IWICFormatConverter    *conv = NULL;
    bool     ok = false;
    bool     uninit = false;
    HRESULT  hr;
    UINT     w = 0u, h = 0u;
    size_t   need = 0u;

    if (out_w) *out_w = 0u;
    if (out_h) *out_h = 0u;
    if (!png || len == 0u || len > (size_t)0xFFFFFFFFu ||
        !out_w || !out_h || !bgra) {
        return false;
    }

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == RPC_E_CHANGED_MODE) {
        uninit = false;
    } else if (SUCCEEDED(hr)) {
        uninit = true;
    } else {
        return false;
    }

    hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWICImagingFactory, (void **)&factory);
    if (SUCCEEDED(hr))
        hr = factory->lpVtbl->CreateStream(factory, &stream);
    if (SUCCEEDED(hr))
        hr = stream->lpVtbl->InitializeFromMemory(stream, (BYTE *)png, (DWORD)len);
    if (SUCCEEDED(hr))
        hr = factory->lpVtbl->CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                      WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr))
        hr = decoder->lpVtbl->GetFrame(decoder, 0u, &frame);
    if (SUCCEEDED(hr))
        hr = frame->lpVtbl->GetSize(frame, &w, &h);
    if (SUCCEEDED(hr)) {
        need = (size_t)w * (size_t)h * 4u;
        if (w == 0u || h == 0u || need > bgra_cap) hr = E_FAIL;
    }
    if (SUCCEEDED(hr))
        hr = factory->lpVtbl->CreateFormatConverter(factory, &conv);
    if (SUCCEEDED(hr))
        hr = conv->lpVtbl->Initialize(conv, (IWICBitmapSource *)frame,
                                      &GUID_WICPixelFormat32bppBGRA,
                                      WICBitmapDitherTypeNone, NULL, 0.0,
                                      WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr))
        hr = conv->lpVtbl->CopyPixels(conv, NULL, w * 4u, (UINT)need, bgra);
    if (SUCCEEDED(hr)) {
        *out_w = (uint32_t)w;
        *out_h = (uint32_t)h;
        ok = true;
    }

    if (conv) conv->lpVtbl->Release(conv);
    if (frame) frame->lpVtbl->Release(frame);
    if (decoder) decoder->lpVtbl->Release(decoder);
    if (stream) stream->lpVtbl->Release(stream);
    if (factory) factory->lpVtbl->Release(factory);
    if (uninit) CoUninitialize();
    return ok;
}

/* ------------------------------------------------------------------------- */
/* 1. Signature, IHDR & chunk structure                                      */
/* ------------------------------------------------------------------------- */
static void test_signature_and_structure(void)
{
    uint8_t *out = g_out + OUT_GUARD;
    size_t len = 0u;
    png_ihdr_t ihdr;
    png_status_t st;

    printf("\n== Group 1: PNG Signature, IHDR & Chunk Structure ==\n");
    memset(g_src, 0xFF, 4u);
    prepare_out(g_out);
    st = png_encode_bgra(g_src, 1u, 1u, 4u, out, OUT_CAP, &len);
    check(st == PNG_OK && len > 0u && len <= png_bound_bytes(1u, 1u),
          "1.1 1x1 encode succeeds within its bound");
    check(tail_untouched(g_out, len), "1.2 1x1 encode wrote exactly len bytes");
    check(png_has_signature(out, len) &&
          out[0] == 0x89u && out[1] == 0x50u && out[2] == 0x4Eu && out[3] == 0x47u &&
          out[4] == 0x0Du && out[5] == 0x0Au && out[6] == 0x1Au && out[7] == 0x0Au,
          "1.3 exact 8-byte PNG signature");
    check(png_read_ihdr(out, len, &ihdr) && ihdr.width == 1u && ihdr.height == 1u,
          "1.4 IHDR parses 1x1 dimensions with valid CRC");
    check(ihdr.bit_depth == 8u && ihdr.color_type == 2u && ihdr.compression == 0u &&
          ihdr.filter == 0u && ihdr.interlace == 0u,
          "1.5 IHDR: 8-bit truecolor RGB, deflate, adaptive filter, no interlace");
    check(png_structure_valid(out, len, true),
          "1.6 all chunks CRC-valid, IDAT present, ends with IEND");

    fill_gradient(g_src, 64u, 64u);
    prepare_out(g_out);
    len = 0u;
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, OUT_CAP, &len);
    check(st == PNG_OK && png_read_ihdr(out, len, &ihdr) &&
          ihdr.width == 64u && ihdr.height == 64u,
          "1.7 64x64 gradient IHDR reports 64x64");
    check(png_structure_valid(out, len, true) && len <= png_bound_bytes(64u, 64u),
          "1.8 64x64 gradient chunk structure valid and bounded");

    /* Corrupt IHDR byte -> CRC mismatch must be rejected by the reader. */
    memcpy(g_out_ref, out, len);
    g_out_ref[OUT_GUARD + 20u] ^= 0x01u;
    check(!png_read_ihdr(g_out_ref + OUT_GUARD, len, &ihdr),
          "1.9 corrupted IHDR fails CRC validation");
    check(!png_structure_valid(g_out_ref + OUT_GUARD, len, true),
          "1.10 corrupted IHDR fails chunk structure walk");

    /* Signature rejection on short input or flipped magic byte. */
    memcpy(g_out_ref, out, len);
    g_out_ref[OUT_GUARD + 1u] ^= 0x80u;
    check(!png_has_signature(g_out_ref + OUT_GUARD, len) &&
          !png_structure_valid(g_out_ref + OUT_GUARD, len, true),
          "1.11 corrupted signature magic rejected");
    check(!png_has_signature(out, 7u) && !png_read_ihdr(out, 32u, &ihdr),
          "1.12 truncated signature/IHDR buffers rejected");
}

/* ------------------------------------------------------------------------- */
/* 2. Bounded output, exact fit & overflow guards                            */
/* ------------------------------------------------------------------------- */
static void test_bounded_output(void)
{
    uint8_t *out = g_out + OUT_GUARD;
    uint8_t *ref = g_out_ref + OUT_GUARD;
    size_t ref_len = 0u, len = 0u;
    png_status_t st;

    printf("\n== Group 2: Bounded Output, Exact Fit & Overflow Guards ==\n");
    fill_noise(g_src, 64u, 64u);
    prepare_out(g_out_ref);
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, ref, OUT_CAP, &ref_len);
    check(st == PNG_OK && ref_len > 1000u && tail_untouched(g_out_ref, ref_len),
          "2.1 incompressible 64x64 noise reference encode succeeds");

    prepare_out(g_out);
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, OUT_CAP, &len);
    check(st == PNG_OK && len == ref_len && memcmp(out, ref, ref_len) == 0 &&
          tail_untouched(g_out, len),
          "2.2 repeated encode is byte-identical and writes exactly len bytes");

    /* Exact fit: out_cap == ref_len must succeed. */
    prepare_out(g_out);
    len = 0u;
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, ref_len, &len);
    check(st == PNG_OK && len == ref_len && memcmp(out, ref, ref_len) == 0,
          "2.3 exact-fit capacity succeeds and matches reference");
    check(tail_untouched(g_out, len), "2.4 exact-fit write stops at capacity edge");

    /* One byte short: bounded stream overflow must fail closed. */
    prepare_out(g_out);
    len = 12345u;
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, ref_len - 1u, &len);
    check(st == PNG_ERR_OUTPUT_TOO_SMALL && len == 0u,
          "2.5 one-byte-short capacity fails with OUTPUT_TOO_SMALL, out_len=0");
    check(tail_untouched(g_out, 0u),
          "2.6 failed encode writes nothing and leaves guards intact");

    prepare_out(g_out);
    len = 999u;
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, PNG_MIN_OUTPUT_BYTES, &len);
    check(st == PNG_ERR_OUTPUT_TOO_SMALL && len == 0u,
          "2.7 minimum-capacity buffer too small for 64x64 noise");
    check(tail_untouched(g_out, 0u),
          "2.8 minimum-capacity overflow never touches tail or guards");

    /* Sweep 64 consecutive short capacities just below the exact boundary. */
    {
        size_t delta;
        bool all_short_ok = true;
        for (delta = 1u; delta <= 64u; ++delta) {
            prepare_out(g_out);
            len = 1u;
            if (png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out, ref_len - delta, &len)
                    != PNG_ERR_OUTPUT_TOO_SMALL ||
                len != 0u || !tail_untouched(g_out, 0u)) {
                all_short_ok = false;
                break;
            }
        }
        check(all_short_ok,
              "2.9 64 consecutive short capacities all fail closed with guards intact");
    }

    /* Over-ceiling capacity rejected before any output write. */
    memset(g_out, 0x3C, sizeof(g_out));
    len = 1u;
    st = png_encode_bgra(g_src, 64u, 64u, 64u * 4u, out,
                         PNG_MAX_OUTPUT_BYTES + 1u, &len);
    {
        size_t i;
        bool untouched = (st == PNG_ERR_OUTPUT_TOO_LARGE && len == 0u);
        for (i = 0u; i < sizeof(g_out) && untouched; ++i) {
            if (g_out[i] != 0x3Cu) untouched = false;
        }
        check(untouched, "2.10 capacity above PNG_MAX_OUTPUT_BYTES rejected without writes");
    }
}

/* ------------------------------------------------------------------------- */
/* 3. WIC decode roundtrip on synthetic frames                               */
/* ------------------------------------------------------------------------- */
static uint8_t g_pad_src[80u * 5u]; /* padded stride: 13 px (52 B) in 80 B rows */

static bool roundtrip_strided(void)
{
    uint8_t *out = g_out + OUT_GUARD;
    size_t len = 0u;
    uint32_t dw = 0u, dh = 0u, x, y;
    const uint32_t w = 13u, h = 5u, stride = 80u;

    memset(g_pad_src, 0xEE, sizeof(g_pad_src)); /* poison row padding */
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            uint8_t *p = g_pad_src + (size_t)y * stride + (size_t)x * 4u;
            p[0] = (uint8_t)(y * 40u + x);
            p[1] = (uint8_t)(200u - x * 9u);
            p[2] = (uint8_t)(y * 50u + 7u);
            p[3] = 0u;
        }
    }
    prepare_out(g_out);
    if (png_encode_bgra(g_pad_src, w, h, stride, out, OUT_CAP, &len) != PNG_OK) {
        return false;
    }
    if (!tail_untouched(g_out, len)) return false;
    if (!decode_png(out, len, &dw, &dh, g_dec, sizeof(g_dec))) return false;
    if (dw != w || dh != h) return false;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            const uint8_t *s = g_pad_src + (size_t)y * stride + (size_t)x * 4u;
            const uint8_t *d = g_dec + ((size_t)y * w + x) * 4u;
            if (s[0] != d[0] || s[1] != d[1] || s[2] != d[2] || d[3] != 255u) {
                return false;
            }
        }
    }
    return true;
}

static bool roundtrip_case(uint32_t w, uint32_t h, bool noise)
{
    uint8_t *out = g_out + OUT_GUARD;
    size_t len = 0u, pixels, i;
    uint32_t dw = 0u, dh = 0u;

    if (noise) {
        fill_noise(g_src, w, h);
    } else {
        fill_gradient(g_src, w, h);
    }
    prepare_out(g_out);
    if (png_encode_bgra(g_src, w, h, w * 4u, out, OUT_CAP, &len) != PNG_OK) {
        return false;
    }
    if (!tail_untouched(g_out, len)) return false;
    if (!png_structure_valid(out, len, true)) return false;
    if (!decode_png(out, len, &dw, &dh, g_dec, sizeof(g_dec))) return false;
    if (dw != w || dh != h) return false;
    pixels = (size_t)w * (size_t)h;
    for (i = 0u; i < pixels; ++i) {
        const uint8_t *s = g_src + i * 4u;
        const uint8_t *d = g_dec + i * 4u;
        if (s[0] != d[0] || s[1] != d[1] || s[2] != d[2]) return false;
        if (d[3] != 255u) return false; /* opaque RGB decoded to BGRA */
    }
    return true;
}

static void test_roundtrip(void)
{
    printf("\n== Group 3: WIC Decode Roundtrip (Synthetic BGRA Frames) ==\n");
    check(roundtrip_case(1u, 1u, false), "3.1 1x1 gradient roundtrip exact");
    check(roundtrip_case(7u, 5u, false), "3.2 7x5 gradient roundtrip exact (sub-block)");
    check(roundtrip_case(63u, 65u, true), "3.3 63x65 noise roundtrip exact (multi-block, tail)");
    check(roundtrip_case(64u, 64u, false), "3.4 64x64 gradient roundtrip exact");
    check(roundtrip_case(64u, 64u, true), "3.5 64x64 noise roundtrip exact (max test frame)");
    check(roundtrip_strided(),
          "3.6 padded-stride (13 px in 80 B rows) roundtrip exact, padding ignored");
}

/* ------------------------------------------------------------------------- */
/* 4. Fail-closed argument & dimension validation                            */
/* ------------------------------------------------------------------------- */
static void test_argument_validation(void)
{
    uint8_t *out = g_out + OUT_GUARD;
    size_t len = 0u;
    size_t i;
    bool untouched = true;

    printf("\n== Group 4: Fail-Closed Argument & Dimension Validation ==\n");
    fill_gradient(g_src, 8u, 8u);
    memset(g_out, 0x6B, sizeof(g_out));

    check(png_encode_bgra(NULL, 8u, 8u, 32u, out, OUT_CAP, &len) == PNG_ERR_INVALID_ARG &&
          len == 0u, "4.1 NULL source rejected");
    check(png_encode_bgra(g_src, 8u, 8u, 32u, NULL, OUT_CAP, &len) == PNG_ERR_INVALID_ARG,
          "4.2 NULL output rejected");
    check(png_encode_bgra(g_src, 8u, 8u, 32u, out, OUT_CAP, NULL) == PNG_ERR_INVALID_ARG,
          "4.3 NULL out_len rejected");
    check(png_encode_bgra(g_src, 0u, 8u, 32u, out, OUT_CAP, &len) == PNG_ERR_DIMENSIONS,
          "4.4 zero width rejected");
    check(png_encode_bgra(g_src, 8u, 0u, 32u, out, OUT_CAP, &len) == PNG_ERR_DIMENSIONS,
          "4.5 zero height rejected");
    check(png_encode_bgra(g_src, PNG_MAX_FRAME_WIDTH + 1u, 8u,
                          (PNG_MAX_FRAME_WIDTH + 1u) * 4u, out, OUT_CAP, &len)
          == PNG_ERR_DIMENSIONS, "4.6 oversize width rejected");
    check(png_encode_bgra(g_src, 8u, PNG_MAX_FRAME_HEIGHT + 1u, 32u,
                          out, OUT_CAP, &len) == PNG_ERR_DIMENSIONS,
          "4.7 oversize height rejected");
    check(png_encode_bgra(g_src, 8u, 8u, 31u, out, OUT_CAP, &len) == PNG_ERR_STRIDE,
          "4.8 undersized stride rejected");
    check(png_encode_bgra(g_src, 8u, 8u, 32u, out, PNG_MIN_OUTPUT_BYTES - 1u, &len)
          == PNG_ERR_OUTPUT_TOO_SMALL, "4.9 out_cap below PNG_MIN_OUTPUT_BYTES rejected");

    for (i = 0u; i < sizeof(g_out); ++i) {
        if (g_out[i] != 0x6Bu) untouched = false;
    }
    check(untouched, "4.10 rejected argument calls never touch the output buffer");
    check(png_status_name(PNG_ERR_STRIDE) != NULL &&
          strcmp(png_status_name(PNG_OK), "PNG_OK") == 0 &&
          strcmp(png_status_name(PNG_ERR_OUTPUT_TOO_SMALL), "PNG_ERR_OUTPUT_TOO_SMALL") == 0,
          "4.11 status names are stable");
}

/* ------------------------------------------------------------------------- */
/* 5. COM lifetime safety                                                    */
/* ------------------------------------------------------------------------- */
static void test_com_lifetime(void)
{
    uint8_t *out = g_out + OUT_GUARD;
    uint8_t *ref = g_out_ref + OUT_GUARD;
    size_t len = 0u, ref_len = 0u;
    HRESULT hr;
    bool all_ok = true;
    bool mta_owned;
    int i;
    uint32_t dw = 0u, dh = 0u;

    printf("\n== Group 5: COM Lifetime Safety (fresh, repeat, caller-owned MTA) ==\n");
    fill_gradient(g_src, 16u, 16u);

    /* Fresh thread: encoder initializes and must uninitialize COM itself. */
    prepare_out(g_out);
    check(png_encode_bgra(g_src, 16u, 16u, 64u, out, OUT_CAP, &len) == PNG_OK,
          "5.1 fresh-thread encode succeeds");
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    check(hr == S_OK, "5.2 COM is uninitialized after encode (balanced CoUninitialize)");
    if (SUCCEEDED(hr)) CoUninitialize();

    /* Repeated encodes: paired init/uninit every call, stable output. */
    for (i = 0; i < 16; ++i) {
        size_t l = 0u;
        prepare_out(g_out);
        if (png_encode_bgra(g_src, 16u, 16u, 64u, out, OUT_CAP, &l) != PNG_OK ||
            l == 0u || !tail_untouched(g_out, l)) {
            all_ok = false;
            break;
        }
        if (i == 0) {
            memcpy(ref, out, l);
            ref_len = l;
        } else if (l != ref_len || memcmp(ref, out, l) != 0) {
            all_ok = false;
            break;
        }
    }
    check(all_ok, "5.3 16 sequential encodes succeed deterministically with balanced COM");

    /* Caller-owned MTA: encoder must use the live apartment and leave it on. */
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
    mta_owned = (hr == S_OK);
    check(hr == S_OK, "5.4 test thread enters caller-owned MTA apartment");

    prepare_out(g_out);
    len = 0u;
    check(png_encode_bgra(g_src, 16u, 16u, 64u, out, OUT_CAP, &len) == PNG_OK &&
          len == ref_len && memcmp(out, ref, ref_len) == 0,
          "5.5 encode succeeds under caller-owned MTA COM");
    check(decode_png(out, len, &dw, &dh, g_dec, sizeof(g_dec)) &&
          dw == 16u && dh == 16u,
          "5.6 decode succeeds under caller-owned MTA COM");
    {
        HRESULT hr2 = CoInitializeEx(NULL, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
        check(hr2 == S_FALSE,
              "5.7 caller COM still initialized after encoder returned");
        if (SUCCEEDED(hr2)) CoUninitialize();
    }
    if (mta_owned) CoUninitialize();
}

/* ------------------------------------------------------------------------- */
/* 6. Bound helper, CRC32 vector & static footprint                          */
/* ------------------------------------------------------------------------- */
static void test_bounds_and_helpers(void)
{
    static const uint8_t crc_vec[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    uint8_t *out = g_out + OUT_GUARD;
    size_t len = 0u, b1, b64, b1080, b4k;

    printf("\n== Group 6: Bound Helper, CRC32 & Static Footprint ==\n");
    check(png_bound_bytes(0u, 10u) == 0u && png_bound_bytes(10u, 0u) == 0u,
          "6.1 bound rejects zero dimensions");
    check(png_bound_bytes(PNG_MAX_FRAME_WIDTH + 1u, 10u) == 0u &&
          png_bound_bytes(10u, PNG_MAX_FRAME_HEIGHT + 1u) == 0u,
          "6.2 bound rejects oversize dimensions");

    b1 = png_bound_bytes(1u, 1u);
    b64 = png_bound_bytes(64u, 64u);
    b1080 = png_bound_bytes(1920u, 1080u);
    b4k = png_bound_bytes(PNG_MAX_FRAME_WIDTH, PNG_MAX_FRAME_HEIGHT);
    check(b1 >= PNG_MIN_OUTPUT_BYTES && b64 > 64u * 64u * 3u &&
          b1080 > (size_t)1920u * 1080u * 3u &&
          b4k > 0u && b4k <= PNG_MAX_OUTPUT_BYTES,
          "6.3 bounds are conservative and within the hard output ceiling");

    fill_noise(g_src, 64u, 64u);
    prepare_out(g_out);
    check(png_encode_bgra(g_src, 64u, 64u, 256u, out, OUT_CAP, &len) == PNG_OK &&
          len <= b64, "6.4 actual 64x64 noise PNG fits its declared bound");
    prepare_out(g_out);
    len = 0u;
    check(png_encode_bgra(g_src, 64u, 64u, 256u, out, b64, &len) == PNG_OK &&
          len <= b64 && tail_untouched(g_out, len),
          "6.5 png_bound_bytes is a usable caller capacity for incompressible data");

    check(png_crc32(crc_vec, 9u) == 0xCBF43926u && png_crc32(NULL, 0u) == 0u,
          "6.6 CRC32 matches standard check vector and empty input");
    check(png_static_bytes() > 0u && png_static_bytes() < (256u * 1024u),
          "6.7 module-static scratch < 256 KB (zero explicit heap)");
}

int main(void)
{
    printf("=== Skydive-OS Bounded WIC PNG Encoder Tests ===\n");
    test_signature_and_structure();
    test_bounded_output();
    test_roundtrip();
    test_argument_validation();
    test_com_lifetime();
    test_bounds_and_helpers();

    printf("\n=== Summary: %d [PASS], %d [FAIL] ===\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
