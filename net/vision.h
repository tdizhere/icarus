#ifndef SKYDIVE_VISION_H
#define SKYDIVE_VISION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * vision.h - OpenRouter free-tier vision planner transport (Windows C11).
 *
 * Contract:
 *  - Zero heap: all buffers are caller-owned or fixed-size stack storage.
 *  - HTTPS only through WinHTTP; certificate validation stays enabled.
 *  - Only explicitly allowlisted OpenRouter model IDs ending in ":free" run.
 *  - The API key is supplied by the caller, copied into a stack header buffer,
 *    scrubbed after WinHttpSendRequest(), and never logged or echoed in errors.
 *  - Request and response sizes are hard-capped by VIS_BODY_MAX and
 *    VIS_RESPONSE_MAX in addition to the caller's buffer capacities.
 *  - Timeouts are bounded and clamped to [VIS_TIMEOUT_MIN_MS, VIS_TIMEOUT_MAX_MS].
 *  - The response parser is strict: one JSON object, exact per-action schema,
 *    no unknown or duplicate fields, no trailing bytes, finite coordinates.
 *  - vis_plan_request() with cfg->dry_run == true validates and serializes the
 *    request but performs no network I/O (used by deterministic tests).
 *
 * The transport is synchronous and not reentrant; use one call at a time.
 */

/* ---- hard limits (bytes unless noted) ---------------------------------- */

#define VIS_MODEL_MAX       96u
#define VIS_KEY_MAX         512u
#define VIS_PROMPT_MAX      1024u
#define VIS_PNG_MAX         (2u * 1024u * 1024u)
#define VIS_B64_MAX         (((VIS_PNG_MAX + 2u) / 3u) * 4u + 1u)
#define VIS_BODY_MAX        (VIS_B64_MAX + 16384u)
#define VIS_RESPONSE_MAX    (32u * 1024u)
#define VIS_CONTENT_MAX     4096u
#define VIS_TEXT_MAX        256u
#define VIS_KEYS_MAX        32u
#define VIS_PIXEL_MAX       100000

#define VIS_TIMEOUT_MIN_MS  1000u
#define VIS_TIMEOUT_MAX_MS  120000u

/* ---- status ------------------------------------------------------------ */

typedef enum {
    VIS_OK              = 0,
    VIS_ERR_NULL        = 1,  /* required pointer was NULL */
    VIS_ERR_MODEL       = 2,  /* model not in the explicit allowlist */
    VIS_ERR_KEY         = 3,  /* missing, empty, or malformed API key */
    VIS_ERR_PROMPT      = 4,  /* empty, too long, or invalid UTF-8 task */
    VIS_ERR_IMAGE       = 5,  /* bad PNG signature or malformed base64 */
    VIS_ERR_BOUNDS      = 6,  /* caller buffer too small / response too large */
    VIS_ERR_TIMEOUT     = 7,  /* WinHTTP timed out */
    VIS_ERR_NETWORK     = 8,  /* WinHTTP failure other than timeout */
    VIS_ERR_HTTP_STATUS = 9,  /* non-200 HTTP status */
    VIS_ERR_PARSE       = 10, /* malformed JSON or parser limit exceeded */
    VIS_ERR_CONTENT     = 11, /* response has no usable message content */
    VIS_ERR_SCHEMA      = 12  /* valid JSON but not an allowed plan */
} vis_status_t;

/* ---- plan -------------------------------------------------------------- */

typedef enum {
    VIS_ACTION_NONE  = 0, /* dry-run result / unset */
    VIS_ACTION_CLICK = 1,
    VIS_ACTION_TYPE  = 2,
    VIS_ACTION_PRESS = 3,
    VIS_ACTION_DONE  = 4,
    VIS_ACTION_GUIDE = 5
} vis_action_t;

typedef enum {
    VIS_COORD_NORM  = 0, /* x,y are fractions in [0,1] of the screenshot */
    VIS_COORD_PIXEL = 1  /* x,y are integer pixels >= 0 */
} vis_coord_mode_t;

/* Model advice only. Native policy must independently authorize input. */
typedef enum { VIS_RISK_UNKNOWN = 0, VIS_RISK_LOW, VIS_RISK_HIGH } vis_risk_t;
typedef enum { VIS_LIMIT_UNKNOWN = 0, VIS_LIMIT_FREE_DAY, VIS_LIMIT_FREE_MINUTE,
               VIS_LIMIT_UPSTREAM } vis_limit_t;

/*
 * Parsed plan. Fields are meaningful only for the matching action:
 *   CLICK : coord + (nx,ny) or (px,py)
 *   TYPE  : text / text_len
 *   PRESS : keys / keys_len (printable key combo, e.g. "ctrl+s")
 *   DONE  : none
 *   GUIDE : text / text_len, optional coord + (nx,ny) or (px,py)
 * text and keys are always NUL-terminated when the parse succeeds.
 */
typedef struct {
    vis_action_t     action;
    vis_risk_t       risk; /* missing risk defaults to unknown */
    vis_coord_mode_t coord;
    double           nx;
    double           ny;
    int32_t          px;
    int32_t          py;
    char             text[VIS_TEXT_MAX];
    size_t           text_len;
    char             keys[VIS_KEYS_MAX];
    size_t           keys_len;
} vis_plan_t;

/*
 * Image input. Set exactly one source:
 *   png + png_len       raw PNG bytes; base64 is produced internally
 *   png_b64 + png_b64_len  already-encoded standard base64 (no data: prefix)
 * The raw form must start with the 8-byte PNG signature.
 */
typedef struct {
    const uint8_t *png;
    size_t         png_len;
    const char    *png_b64;
    size_t         png_b64_len;
} vis_image_t;

typedef struct {
    const char *api_key; /* caller-owned; never logged */
    const char *model;   /* allowlisted free model or openrouter/free */

    uint32_t resolve_timeout_ms; /* 0 => default 5000, clamped */
    uint32_t connect_timeout_ms; /* 0 => default 5000, clamped */
    uint32_t send_timeout_ms;    /* 0 => default 15000, clamped */
    uint32_t receive_timeout_ms; /* 0 => default 30000, clamped */

    bool dry_run; /* true => build + validate only, no network I/O */
} vis_config_t;

typedef struct {
    vis_plan_t plan;
    uint32_t   http_status;
    vis_limit_t limit_source;
    uint32_t   retry_after_seconds;
    size_t     request_len;
    size_t     response_len;
} vis_result_t;

/* ---- API --------------------------------------------------------------- */

/* Fill cfg with safe defaults (NULL key/model, bounded timeouts, dry_run=false). */
void vis_config_init(vis_config_t *cfg);

/* True only for an exact allowlisted free model or the free router. */
bool vis_model_allowed(const char *model);

/*
 * Standard base64 (RFC 4648, with padding) encode into dst.
 * Returns false for NULL/empty input, overflow, or dst_cap too small.
 * On success dst is NUL-terminated and *out_len receives the encoded length.
 * out_len may be NULL.
 */
bool vis_base64_encode(const uint8_t *src, size_t src_len,
                       char *dst, size_t dst_cap, size_t *out_len);

/* Strict structural validation of standard padded base64. */
bool vis_base64_valid(const char *b64, size_t b64_len);

/*
 * Serialize one OpenRouter chat-completions request into out.
 * The body includes the strict planner schema, the caller task, and either
 * the raw PNG (encoded internally) or the supplied base64 image.
 * Returns VIS_OK, VIS_ERR_*; out is NUL-terminated on success.
 * out_len may be NULL.
 */
int vis_build_request_body(const char *model,
                           const char *task,
                           const vis_image_t *image,
                           char *out, size_t out_cap, size_t *out_len);

/*
 * Parse one strict plan object, e.g. {"action":"click","x":0.5,"y":0.2}.
 * json_len is explicit; embedded NUL bytes are rejected as malformed.
 */
int vis_parse_plan(const char *json, size_t json_len, vis_plan_t *out);

/*
 * Parse an OpenRouter chat-completions envelope, extract
 * choices[0].message.content, then run vis_parse_plan() on that content.
 * Unknown envelope fields are skipped; duplicate choices/message/content are
 * rejected. Missing content returns VIS_ERR_CONTENT.
 */
int vis_parse_completion(const char *json, size_t json_len, vis_plan_t *out);

/* Classify known provider error metadata without exposing its message. */
vis_limit_t vis_classify_limit(const char *json, size_t json_len);

/*
 * Build the request, optionally perform one HTTPS POST to
 * https://openrouter.ai/api/v1/chat/completions, then parse the response.
 *
 * request_buf receives the serialized body (NUL-terminated) and must be at
 * least large enough for it. response_buf receives the bounded response body
 * (NUL-terminated). Caps above VIS_BODY_MAX / VIS_RESPONSE_MAX are clamped.
 *
 * When cfg->dry_run is true no network call is made: the request is built and
 * validated, out->request_len is set, and out->plan.action is VIS_ACTION_NONE.
 * The API key is never written to request_buf or any error string.
 */
int vis_plan_request(const vis_config_t *cfg,
                     const char *task,
                     const vis_image_t *image,
                     char *request_buf, size_t request_cap,
                     char *response_buf, size_t response_cap,
                     vis_result_t *out);

/* Stable diagnostic name; never contains caller data. */
const char *vis_status_name(int status);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_VISION_H */
