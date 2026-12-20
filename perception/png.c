/*
 * png.c - bounded BGRA -> PNG screen-frame encoder over Windows Imaging
 * Component. Zero explicit heap allocation, bounded custom IStream output,
 * balanced COM lifetime, fail-closed error reporting.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <initguid.h>
#include <objbase.h>
#include <wincodec.h>
#include <string.h>

#include "png.h"

/* Converted BGR row-block scratch: 3840 * 3 * 8 = 92,160 bytes. */
#define PNG_SCRATCH_ROWS  8u
#define PNG_SCRATCH_BYTES (PNG_MAX_FRAME_WIDTH * 3u * PNG_SCRATCH_ROWS)

static _Alignas(16) uint8_t g_png_row_scratch[PNG_SCRATCH_BYTES];
static volatile LONG        g_png_busy = 0;

_Static_assert(PNG_SCRATCH_BYTES == 92160u, "PNG scratch must stay bounded");
_Static_assert(PNG_MIN_OUTPUT_BYTES < PNG_MAX_OUTPUT_BYTES, "PNG output bounds");

size_t png_static_bytes(void)
{
    return sizeof(g_png_row_scratch);
}

/* ========================================================================= */
/* Bounded write-only IStream over the caller's fixed-capacity output buffer */
/* ========================================================================= */

typedef struct {
    IStream  base;
    uint8_t *buf;
    size_t   cap;
    size_t   pos;      /* current seek offset, always <= cap */
    size_t   written;  /* high-water mark of written bytes, <= cap */
    bool     overflow; /* a write/seek/setsize exceeded cap */
    bool     failed;   /* sticky stream failure */
    LONG     refs;
} png_stream_t;

static HRESULT WINAPI png_stream_qi(IStream *iface, REFIID riid, void **ppv)
{
    png_stream_t *s = (png_stream_t *)iface;

    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (IsEqualIID(riid, &IID_IUnknown) ||
        IsEqualIID(riid, &IID_IStream) ||
        IsEqualIID(riid, &IID_ISequentialStream)) {
        *ppv = iface;
        InterlockedIncrement(&s->refs);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG WINAPI png_stream_addref(IStream *iface)
{
    png_stream_t *s = (png_stream_t *)iface;
    return (ULONG)InterlockedIncrement(&s->refs);
}

static ULONG WINAPI png_stream_release(IStream *iface)
{
    png_stream_t *s = (png_stream_t *)iface;
    /* Stream lives on the encoder stack and is never freed by WIC. */
    return (ULONG)InterlockedDecrement(&s->refs);
}

static HRESULT WINAPI png_stream_read(IStream *iface, void *pv, ULONG cb, ULONG *pcb_read)
{
    (void)iface;
    (void)pv;
    (void)cb;
    if (pcb_read) *pcb_read = 0u;
    return S_FALSE; /* write-only stream: zero bytes read */
}

static HRESULT WINAPI png_stream_write(IStream *iface, const void *pv, ULONG cb, ULONG *pcb_written)
{
    png_stream_t *s = (png_stream_t *)iface;

    if (pcb_written) *pcb_written = 0u;
    if (!s) return E_POINTER;
    if (!pv && cb > 0u) return STG_E_INVALIDPOINTER;
    if (s->failed) return s->overflow ? STG_E_MEDIUMFULL : E_FAIL;
    if ((size_t)cb > s->cap - s->pos) {
        s->overflow = true;
        s->failed = true;
        return STG_E_MEDIUMFULL;
    }
    if (s->pos > s->written) {
        memset(s->buf + s->written, 0, s->pos - s->written);
        s->written = s->pos;
    }
    if (cb > 0u) {
        memcpy(s->buf + s->pos, pv, (size_t)cb);
        s->pos += (size_t)cb;
        if (s->pos > s->written) s->written = s->pos;
    }
    if (pcb_written) *pcb_written = cb;
    return S_OK;
}

static HRESULT WINAPI png_stream_seek(IStream *iface,
                                      LARGE_INTEGER move,
                                      DWORD origin,
                                      ULARGE_INTEGER *new_pos)
{
    png_stream_t *s = (png_stream_t *)iface;
    int64_t base;
    int64_t target;

    if (new_pos) new_pos->QuadPart = 0ULL;
    if (!s) return E_POINTER;
    if (s->failed) return s->overflow ? STG_E_MEDIUMFULL : E_FAIL;

    switch (origin) {
    case STREAM_SEEK_SET: base = 0; break;
    case STREAM_SEEK_CUR: base = (int64_t)s->pos; break;
    case STREAM_SEEK_END: base = (int64_t)s->written; break;
    default: return STG_E_INVALIDFUNCTION;
    }

    /* Bounded arithmetic: cap <= PNG_MAX_OUTPUT_BYTES so base is small. */
    if (move.QuadPart < 0) {
        if (move.QuadPart < -base) {
            return STG_E_INVALIDFUNCTION; /* negative target */
        }
        target = base + move.QuadPart;
    } else {
        if (move.QuadPart > (int64_t)s->cap - base) {
            s->overflow = true;
            s->failed = true;
            return STG_E_INVALIDFUNCTION;
        }
        target = base + move.QuadPart;
    }
    if (target < 0 || (uint64_t)target > (uint64_t)s->cap) {
        s->overflow = true;
        s->failed = true;
        return STG_E_INVALIDFUNCTION;
    }
    s->pos = (size_t)target;
    if (new_pos) new_pos->QuadPart = (ULONGLONG)s->pos;
    return S_OK;
}

static HRESULT WINAPI png_stream_setsize(IStream *iface, ULARGE_INTEGER new_size)
{
    png_stream_t *s = (png_stream_t *)iface;
    size_t n;

    if (!s) return E_POINTER;
    if (new_size.QuadPart > (ULONGLONG)s->cap) {
        s->overflow = true;
        s->failed = true;
        return STG_E_MEDIUMFULL;
    }
    n = (size_t)new_size.QuadPart;
    if (n > s->written) {
        memset(s->buf + s->written, 0, n - s->written);
        s->written = n;
    }
    return S_OK;
}

static HRESULT WINAPI png_stream_copyto(IStream *iface,
                                        IStream *dest,
                                        ULARGE_INTEGER cb,
                                        ULARGE_INTEGER *read,
                                        ULARGE_INTEGER *written)
{
    (void)iface; (void)dest; (void)cb;
    if (read) read->QuadPart = 0ULL;
    if (written) written->QuadPart = 0ULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI png_stream_commit(IStream *iface, DWORD flags)
{
    (void)iface; (void)flags;
    return S_OK;
}

static HRESULT WINAPI png_stream_revert(IStream *iface)
{
    (void)iface;
    return S_OK;
}

static HRESULT WINAPI png_stream_lockregion(IStream *iface, ULARGE_INTEGER off, ULARGE_INTEGER len, DWORD type)
{
    (void)iface; (void)off; (void)len; (void)type;
    return STG_E_INVALIDFUNCTION;
}

static HRESULT WINAPI png_stream_unlockregion(IStream *iface, ULARGE_INTEGER off, ULARGE_INTEGER len, DWORD type)
{
    (void)iface; (void)off; (void)len; (void)type;
    return STG_E_INVALIDFUNCTION;
}

static HRESULT WINAPI png_stream_stat(IStream *iface, STATSTG *stat, DWORD flags)
{
    png_stream_t *s = (png_stream_t *)iface;

    (void)flags;
    if (!stat) return STG_E_INVALIDPOINTER;
    if (!s) return E_POINTER;
    memset(stat, 0, sizeof(*stat));
    stat->type = STGTY_STREAM;
    stat->cbSize.QuadPart = (ULONGLONG)s->written;
    stat->grfMode = STGM_WRITE | STGM_CREATE;
    stat->grfLocksSupported = 0u;
    stat->pwcsName = NULL; /* no allocation; callers must not free a name */
    return S_OK;
}

static HRESULT WINAPI png_stream_clone(IStream *iface, IStream **out)
{
    (void)iface;
    if (out) *out = NULL;
    return E_NOTIMPL;
}

/* Standard COM vtable order (objidl.h IStreamVtbl). */
/* Non-const: MinGW declares IStream::lpVtbl as a non-const pointer. */
static IStreamVtbl g_png_stream_vtbl = {
    png_stream_qi,
    png_stream_addref,
    png_stream_release,
    png_stream_read,
    png_stream_write,
    png_stream_seek,
    png_stream_setsize,
    png_stream_copyto,
    png_stream_commit,
    png_stream_revert,
    png_stream_lockregion,
    png_stream_unlockregion,
    png_stream_stat,
    png_stream_clone
};

static void png_stream_init(png_stream_t *s, uint8_t *buf, size_t cap)
{
    memset(s, 0, sizeof(*s));
    s->base.lpVtbl = &g_png_stream_vtbl;
    s->buf = buf;
    s->cap = cap;
    s->refs = 1;
}

/* ========================================================================= */
/* Encoding                                                                  */
/* ========================================================================= */

typedef struct {
    bool uninit; /* true iff this call's CoInitializeEx must be paired */
} png_com_t;

static png_status_t png_com_enter(png_com_t *com)
{
    HRESULT hr;

    com->uninit = false;
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == RPC_E_CHANGED_MODE) {
        /* COM is already live on this thread in another apartment model. */
        return PNG_OK;
    }
    if (FAILED(hr)) return PNG_ERR_COM;
    com->uninit = true; /* S_OK or S_FALSE both require CoUninitialize */
    return PNG_OK;
}

static void png_bgra_row_to_bgr(const uint8_t *src, uint8_t *dst, uint32_t width)
{
    uint32_t x;
    for (x = 0u; x < width; ++x) {
        dst[x * 3u + 0u] = src[x * 4u + 0u];
        dst[x * 3u + 1u] = src[x * 4u + 1u];
        dst[x * 3u + 2u] = src[x * 4u + 2u];
    }
}

static png_status_t png_encode_locked(const uint8_t *bgra,
                                      uint32_t       width,
                                      uint32_t       height,
                                      uint32_t       stride_bytes,
                                      uint8_t       *out,
                                      size_t         out_cap,
                                      size_t        *out_len)
{
    IWICImagingFactory     *factory = NULL;
    IWICBitmapEncoder      *encoder = NULL;
    IWICBitmapFrameEncode  *frame = NULL;
    png_stream_t            stream;
    png_status_t            status = PNG_OK;
    const uint32_t          row_stride = width * 3u; /* max 11,520 B */
    uint32_t                row = 0u;
    HRESULT                 hr;

    png_stream_init(&stream, out, out_cap);

    hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory) {
        status = PNG_ERR_WIC;
        goto done;
    }

    hr = factory->lpVtbl->CreateEncoder(factory, &GUID_ContainerFormatPng,
                                        NULL, &encoder);
    if (FAILED(hr) || !encoder) {
        status = PNG_ERR_WIC;
        goto done;
    }

    hr = encoder->lpVtbl->Initialize(encoder, (IStream *)&stream,
                                     WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        status = PNG_ERR_WIC;
        goto done;
    }

    hr = encoder->lpVtbl->CreateNewFrame(encoder, &frame, NULL);
    if (FAILED(hr) || !frame) {
        status = PNG_ERR_WIC;
        goto done;
    }

    hr = frame->lpVtbl->Initialize(frame, NULL);
    if (FAILED(hr)) {
        status = PNG_ERR_WIC;
        goto done;
    }

    hr = frame->lpVtbl->SetSize(frame, width, height);
    if (FAILED(hr)) {
        status = PNG_ERR_WIC;
        goto done;
    }

    /* pHYs is optional metadata; ignore failures. */
    (void)frame->lpVtbl->SetResolution(frame, 96.0, 96.0);

    /* 24bpp BGR: PNG color type 2, alpha byte dropped (screen alpha is junk). */
    {
        WICPixelFormatGUID bgr24 = GUID_WICPixelFormat24bppBGR;
        hr = frame->lpVtbl->SetPixelFormat(frame, &bgr24);
    }
    if (FAILED(hr)) {
        status = PNG_ERR_WIC;
        goto done;
    }

    while (row < height) {
        uint32_t rows = height - row;
        uint32_t r;
        UINT     cb_rows;

        if (rows > PNG_SCRATCH_ROWS) rows = PNG_SCRATCH_ROWS;
        for (r = 0u; r < rows; ++r) {
            const uint8_t *src = bgra + (size_t)(row + r) * (size_t)stride_bytes;
            uint8_t *dst = g_png_row_scratch + (size_t)r * (size_t)row_stride;
            png_bgra_row_to_bgr(src, dst, width);
        }
        cb_rows = rows * row_stride;
        hr = frame->lpVtbl->WritePixels(frame, rows, row_stride, cb_rows,
                                        g_png_row_scratch);
        if (FAILED(hr)) {
            status = stream.overflow ? PNG_ERR_OUTPUT_TOO_SMALL : PNG_ERR_ENCODE;
            goto done;
        }
        row += rows;
    }

    hr = frame->lpVtbl->Commit(frame);
    if (FAILED(hr)) {
        status = stream.overflow ? PNG_ERR_OUTPUT_TOO_SMALL : PNG_ERR_ENCODE;
        goto done;
    }

    hr = encoder->lpVtbl->Commit(encoder);
    if (FAILED(hr)) {
        status = stream.overflow ? PNG_ERR_OUTPUT_TOO_SMALL : PNG_ERR_ENCODE;
        goto done;
    }

    /* Fail-closed: any stream overflow or impossible size rejects the output. */
    if (stream.failed || stream.overflow) {
        status = PNG_ERR_OUTPUT_TOO_SMALL;
        goto done;
    }
    if (stream.written == 0u || stream.written > out_cap) {
        status = PNG_ERR_ENCODE;
        goto done;
    }
    *out_len = stream.written;
    status = PNG_OK;

done:
    if (frame) frame->lpVtbl->Release(frame);
    if (encoder) encoder->lpVtbl->Release(encoder);
    if (factory) factory->lpVtbl->Release(factory);
    return status;
}

png_status_t png_encode_bgra(const uint8_t *bgra,
                             uint32_t       width,
                             uint32_t       height,
                             uint32_t       stride_bytes,
                             uint8_t       *out,
                             size_t         out_cap,
                             size_t        *out_len)
{
    png_com_t    com;
    png_status_t status;

    if (out_len) *out_len = 0u;
    if (!bgra || !out || !out_len) return PNG_ERR_INVALID_ARG;
    if (width == 0u || height == 0u ||
        width > PNG_MAX_FRAME_WIDTH || height > PNG_MAX_FRAME_HEIGHT) {
        return PNG_ERR_DIMENSIONS;
    }
    if ((uint64_t)stride_bytes < (uint64_t)width * 4ULL) {
        return PNG_ERR_STRIDE;
    }
    if (out_cap < PNG_MIN_OUTPUT_BYTES) return PNG_ERR_OUTPUT_TOO_SMALL;
    if (out_cap > PNG_MAX_OUTPUT_BYTES) return PNG_ERR_OUTPUT_TOO_LARGE;

    if (InterlockedCompareExchange(&g_png_busy, 1, 0) != 0) {
        return PNG_ERR_BUSY;
    }

    status = png_com_enter(&com);
    if (status == PNG_OK) {
        status = png_encode_locked(bgra, width, height, stride_bytes,
                                   out, out_cap, out_len);
        if (com.uninit) CoUninitialize();
    }

    InterlockedExchange(&g_png_busy, 0);
    return status;
}

/* ========================================================================= */
/* Bounds, structural helpers, CRC32                                         */
/* ========================================================================= */

size_t png_bound_bytes(uint32_t width, uint32_t height)
{
    uint64_t raw;
    uint64_t bound;

    if (width == 0u || height == 0u ||
        width > PNG_MAX_FRAME_WIDTH || height > PNG_MAX_FRAME_HEIGHT) {
        return 0u;
    }
    /* Raw scanlines: 1 filter byte + 3 BGR bytes per pixel. Observed WIC
     * overhead on incompressible frames is ~0.12% (deflate expansion plus
     * <= 64 KiB IDAT chunk headers). Budget ~1.66% margin so the bound is a
     * usable caller capacity: raw + raw/64 + raw/1024 + 1 KiB + 57 B. */
    raw = (uint64_t)height * (1ULL + (uint64_t)width * 3ULL);
    bound = 8ULL + 25ULL + 12ULL + 12ULL + raw +
            (raw / 64ULL) + (raw / 1024ULL) + 1024ULL;
    if (bound > (uint64_t)PNG_MAX_OUTPUT_BYTES) return 0u;
    return (size_t)bound;
}

uint32_t png_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;

    if (!data && len > 0u) return 0u;
    for (i = 0u; i < len; ++i) {
        uint32_t c = (crc ^ (uint32_t)data[i]) & 0xFFu;
        int k;
        for (k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        crc = (crc >> 8) ^ c;
    }
    return crc ^ 0xFFFFFFFFu;
}

bool png_has_signature(const uint8_t *png, size_t len)
{
    static const uint8_t sig[8] = {
        0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au
    };
    if (!png || len < sizeof(sig)) return false;
    return memcmp(png, sig, sizeof(sig)) == 0;
}

static uint32_t png_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

bool png_read_ihdr(const uint8_t *png, size_t len, png_ihdr_t *out)
{
    uint32_t stored_crc;
    uint32_t calc_crc;

    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!png || len < 33u) return false; /* 8 sig + 4 len + 4 type + 13 + 4 crc */
    if (!png_has_signature(png, len)) return false;
    if (png_be32(png + 8u) != 13u) return false;
    if (memcmp(png + 12u, "IHDR", 4u) != 0) return false;
    stored_crc = png_be32(png + 29u);
    calc_crc = png_crc32(png + 12u, 4u + 13u);
    if (stored_crc != calc_crc) return false;

    out->width       = png_be32(png + 16u);
    out->height      = png_be32(png + 20u);
    out->bit_depth   = png[24u];
    out->color_type  = png[25u];
    out->compression = png[26u];
    out->filter      = png[27u];
    out->interlace   = png[28u];
    if (out->width == 0u || out->height == 0u) return false;
    return true;
}

const char *png_status_name(png_status_t status)
{
    switch (status) {
    case PNG_OK:                   return "PNG_OK";
    case PNG_ERR_INVALID_ARG:      return "PNG_ERR_INVALID_ARG";
    case PNG_ERR_DIMENSIONS:       return "PNG_ERR_DIMENSIONS";
    case PNG_ERR_STRIDE:           return "PNG_ERR_STRIDE";
    case PNG_ERR_OUTPUT_TOO_SMALL: return "PNG_ERR_OUTPUT_TOO_SMALL";
    case PNG_ERR_OUTPUT_TOO_LARGE: return "PNG_ERR_OUTPUT_TOO_LARGE";
    case PNG_ERR_BUSY:             return "PNG_ERR_BUSY";
    case PNG_ERR_COM:              return "PNG_ERR_COM";
    case PNG_ERR_WIC:              return "PNG_ERR_WIC";
    case PNG_ERR_ENCODE:           return "PNG_ERR_ENCODE";
    default:                       return "PNG_ERR_UNKNOWN";
    }
}
