/*
 * test_vision.c - deterministic tests for vision.h / vision.c.
 *
 * No network calls are made. The transport is exercised only through
 * cfg.dry_run == true, which serializes and validates the request without
 * opening WinHTTP. Parser and serializer paths use fixed buffers.
 *
 * Build:
 *   gcc -Wall -Wextra -Werror -std=c11 -O2 -Inet \
 *       net/vision.c tests/net/test_vision.c \
 *       -o tests/net/test_vision.exe -lwinhttp
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vision.h"

static int g_total = 0;
static int g_failed = 0;

static void check(bool ok, const char *name)
{
    ++g_total;
    if (!ok) ++g_failed;
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
}

static bool has(const char *haystack, const char *needle)
{
    return strstr(haystack, needle) != NULL;
}

static int parse_plan_str(const char *s, vis_plan_t *p)
{
    return vis_parse_plan(s, strlen(s), p);
}

static int parse_resp_str(const char *s, vis_plan_t *p)
{
    return vis_parse_completion(s, strlen(s), p);
}

static bool bad_plan(const char *s)
{
    vis_plan_t p;
    return parse_plan_str(s, &p) != VIS_OK;
}

static bool bad_resp(const char *s)
{
    vis_plan_t p;
    return parse_resp_str(s, &p) != VIS_OK;
}

/* Static scratch keeps the large limits off the Windows default stack. */
static char g_body[VIS_BODY_MAX];
static char g_resp[VIS_RESPONSE_MAX];
static char g_b64[VIS_B64_MAX];
static char g_big[VIS_PROMPT_MAX + 8u];
static char g_long_key[VIS_KEY_MAX + 8u];

/* Minimal well-formed PNG prefix; only the signature is inspected. */
static const uint8_t k_png[] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    0x00u, 0x01u, 0x02u, 0x03u, 0xFEu, 0xFFu, 0x7Fu
};

static vis_image_t raw_image(void)
{
    vis_image_t img;
    memset(&img, 0, sizeof img);
    img.png = k_png;
    img.png_len = sizeof k_png;
    return img;
}

static vis_config_t make_cfg(void)
{
    vis_config_t cfg;
    vis_config_init(&cfg);
    cfg.api_key = "sk-or-v1-test-key";
    cfg.model = "nvidia/nemotron-3.5-super-vl:free";
    cfg.dry_run = true;
    return cfg;
}

static const char k_ok_resp[] =
    "{\"id\":\"gen-1\",\"model\":\"nvidia/nemotron-3.5-super-vl:free\","
    "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\","
    "\"content\":\"{\\\"action\\\":\\\"click\\\",\\\"x\\\":0.5,"
    "\\\"y\\\":0.25}\"},"
    "\"finish_reason\":\"stop\"}],"
    "\"usage\":{\"prompt_tokens\":1,\"completion_tokens\":2}}";

int main(void)
{
    vis_plan_t p;
    vis_config_t cfg;
    vis_image_t img;
    vis_result_t res;
    size_t n = 0u;
    int st;

    /* ================= A. status and config defaults ================= */

    check(strcmp(vis_status_name(VIS_OK), "VIS_OK") == 0,
          "A1 status name VIS_OK");
    check(strcmp(vis_status_name(VIS_ERR_SCHEMA), "VIS_ERR_SCHEMA") == 0,
          "A2 status name VIS_ERR_SCHEMA");
    check(vis_status_name(12345) != NULL,
          "A3 unknown status has stable name");

    memset(&cfg, 0xAA, sizeof cfg);
    vis_config_init(&cfg);
    check(cfg.api_key == NULL && cfg.model == NULL &&
          cfg.resolve_timeout_ms == 5000u &&
          cfg.connect_timeout_ms == 5000u &&
          cfg.send_timeout_ms == 15000u &&
          cfg.receive_timeout_ms == 30000u &&
          cfg.dry_run == false,
          "A4 config init defaults");
    vis_config_init(NULL);
    check(true, "A5 config init NULL is safe");

    /* ================= B. explicit :free model allowlist ================= */

    check(vis_model_allowed("nvidia/nemotron-3.5-super-vl:free"),
          "B1 allowlisted vision model accepted");
    check(vis_model_allowed("google/gemma-4-31b-it:free"),
          "B2 second allowlisted model accepted");
    check(!vis_model_allowed(NULL), "B3 NULL model rejected");
    check(!vis_model_allowed(""), "B4 empty model rejected");
    check(!vis_model_allowed("nvidia/nemotron-3.5-super-vl"),
          "B5 missing :free suffix rejected");
    check(!vis_model_allowed("nvidia/nemotron-3.5-super-vl:free "),
          "B6 trailing space rejected");
    check(!vis_model_allowed("vendor/model:free"),
          "B7 unknown :free model rejected");
    check(vis_model_allowed("openrouter/free"),
          "B8 explicit zero-cost free router accepted");
    memset(g_big, 'a', sizeof g_big);
    g_big[sizeof g_big - 1u] = '\0';
    check(!vis_model_allowed(g_big), "B9 overlong model rejected");

    /* ================= C. base64 ================= */

    check(vis_base64_encode((const uint8_t *)"Man", 3u, g_b64, sizeof g_b64,
                            &n) &&
          n == 4u && strcmp(g_b64, "TWFu") == 0,
          "C1 encode Man");
    check(vis_base64_encode((const uint8_t *)"Ma", 2u, g_b64, sizeof g_b64,
                            &n) &&
          strcmp(g_b64, "TWE=") == 0,
          "C2 encode Ma with one pad");
    check(vis_base64_encode((const uint8_t *)"M", 1u, g_b64, sizeof g_b64,
                            &n) &&
          strcmp(g_b64, "TQ==") == 0,
          "C3 encode M with two pads");
    check(!vis_base64_encode(NULL, 1u, g_b64, sizeof g_b64, &n),
          "C4 encode NULL source rejected");
    check(!vis_base64_encode((const uint8_t *)"", 0u, g_b64, sizeof g_b64, &n),
          "C5 encode empty source rejected");
    check(!vis_base64_encode((const uint8_t *)"M", 1u, g_b64, 4u, &n),
          "C6 encode rejects missing NUL room");
    check(vis_base64_encode((const uint8_t *)"M", 1u, g_b64, 5u, &n),
          "C7 encode accepts exact cap");
    check(!vis_base64_encode((const uint8_t *)"M", 1u, NULL, 5u, &n),
          "C8 encode NULL destination rejected");

    check(vis_base64_valid("TWFu", 4u), "C9 valid unpadded group");
    check(vis_base64_valid("TWE=", 4u), "C10 valid one pad");
    check(vis_base64_valid("TQ==", 4u), "C11 valid two pads");
    check(!vis_base64_valid("TWFu=", 5u), "C12 bad length rejected");
    check(!vis_base64_valid("TQ=", 3u), "C13 short length rejected");
    check(!vis_base64_valid("T===", 4u), "C14 excess padding rejected");
    check(!vis_base64_valid("TQ=A", 4u), "C15 pad before end rejected");
    check(!vis_base64_valid("!!!!", 4u), "C16 bad alphabet rejected");
    check(!vis_base64_valid("TR==", 4u), "C17 unused low bits rejected");
    check(!vis_base64_valid("TWF=", 4u), "C18 unused low bits rejected");
    check(!vis_base64_valid(NULL, 4u), "C19 NULL base64 rejected");
    check(!vis_base64_valid("", 0u), "C20 empty base64 rejected");

    check(vis_base64_encode(k_png, sizeof k_png, g_b64, sizeof g_b64, &n),
          "C21 encode PNG bytes");
    check(vis_base64_valid(g_b64, n), "C22 encoded PNG validates");
    check(n == (((sizeof k_png + 2u) / 3u) * 4u),
          "C23 encoded PNG length is exact");

    /* ================= D. request serializer ================= */

    img = raw_image();
    st = vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                "click the search box", &img,
                                g_body, sizeof g_body, &n);
    check(st == VIS_OK && n > 0u && n == strlen(g_body),
          "D1 build request body");
    check(has(g_body, "\"model\":\"nvidia/nemotron-3.5-super-vl:free\""),
          "D2 model serialized");
    check(has(g_body, "\"role\":\"system\""), "D3 system schema message present");
    check(has(g_body, "\"role\":\"user\""), "D4 user message present");
    check(has(g_body, "\"type\":\"image_url\""), "D5 image part present");
    check(has(g_body, "\"url\":\"data:image/png;base64,"),
          "D6 data URL prefix present");
    check(has(g_body, g_b64), "D7 raw PNG encoded into request");
    check(has(g_body, "click the search box"), "D8 task text present");
    check(has(g_body, "\"temperature\":0"), "D9 deterministic temperature");
    check(has(g_body, "\"max_tokens\":256"), "D10 bounded max_tokens");
    check(has(g_body, "\"max_price\":{\"prompt\":0,\"completion\":0,\"request\":0,\"image\":0}"),
          "D10a provider price ceiling is zero");
    check(has(g_body, "\"allow_fallbacks\":false"), "D10b provider fallback disabled");
    check(!has(g_body, "sk-or-v1-test-key"), "D11 key never in request body");
    st = vis_build_request_body("openrouter/free", "task", &img,
                                g_body, sizeof g_body, &n);
    check(st == VIS_OK && has(g_body, "\"model\":\"openrouter/free\"") &&
          has(g_body, "\"max_price\":{\"prompt\":0"), "free router retains zero-price ceiling");

    st = vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                "say \"hi\" \\ then\tend", &img,
                                g_body, sizeof g_body, &n);
    check(st == VIS_OK && has(g_body, "say \\\"hi\\\" \\\\ then\\tend"),
          "D12 task JSON escaping");

    st = vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                "line1\nline2", &img,
                                g_body, sizeof g_body, &n);
    check(st == VIS_OK && has(g_body, "line1\\nline2"),
          "D13 newline escaped, not raw");

    {
        vis_image_t bimg;
        memset(&bimg, 0, sizeof bimg);
        bimg.png_b64 = g_b64;
        bimg.png_b64_len = strlen(g_b64);
        st = vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                    "task", &bimg,
                                    g_body, sizeof g_body, &n);
        check(st == VIS_OK && has(g_body, g_b64),
              "D14 pre-encoded base64 accepted");
    }

    check(vis_build_request_body(NULL, "task", &img, g_body, sizeof g_body,
                                 &n) == VIS_ERR_NULL,
          "D15 NULL model rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", NULL,
                                 &img, g_body, sizeof g_body, &n) ==
          VIS_ERR_NULL,
          "D16 NULL task rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", "task",
                                 NULL, g_body, sizeof g_body, &n) ==
          VIS_ERR_NULL,
          "D17 NULL image rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", "task",
                                 &img, NULL, sizeof g_body, &n) ==
          VIS_ERR_NULL,
          "D18 NULL output rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", "task",
                                 &img, g_body, 0u, &n) == VIS_ERR_NULL,
          "D19 zero output cap rejected");
    check(vis_build_request_body("vendor/model:free", "task", &img,
                                 g_body, sizeof g_body, &n) == VIS_ERR_MODEL,
          "D20 non-allowlisted model rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", "",
                                 &img, g_body, sizeof g_body, &n) ==
          VIS_ERR_PROMPT,
          "D21 empty task rejected");
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                 "\xC3\x28", &img,
                                 g_body, sizeof g_body, &n) ==
          VIS_ERR_PROMPT,
          "D22 invalid UTF-8 task rejected");
    memset(g_big, 'a', VIS_PROMPT_MAX);
    g_big[VIS_PROMPT_MAX] = '\0';
    check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free", g_big,
                                 &img, g_body, sizeof g_body, &n) ==
          VIS_ERR_PROMPT,
          "D23 overlong task rejected");

    {
        vis_image_t bad;
        uint8_t badsig[sizeof k_png];

        memset(&bad, 0, sizeof bad);
        bad.png = k_png;
        bad.png_len = sizeof k_png;
        bad.png_b64 = "TWFu";
        bad.png_b64_len = 4u;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D24 both image sources rejected");

        memset(&bad, 0, sizeof bad);
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D25 no image source rejected");

        memset(&bad, 0, sizeof bad);
        bad.png = k_png;
        bad.png_len = 7u;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D26 short PNG rejected");

        memcpy(badsig, k_png, sizeof k_png);
        badsig[0] = 0x00u;
        memset(&bad, 0, sizeof bad);
        bad.png = badsig;
        bad.png_len = sizeof badsig;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D27 bad PNG signature rejected");

        memset(&bad, 0, sizeof bad);
        bad.png = k_png;
        bad.png_len = VIS_PNG_MAX + 1u;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D28 oversized PNG rejected before read");

        memset(&bad, 0, sizeof bad);
        bad.png_b64 = "TQ=";
        bad.png_b64_len = 3u;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D29 malformed base64 image rejected");

        memset(&bad, 0, sizeof bad);
        bad.png_b64 = g_b64;
        bad.png_b64_len = VIS_B64_MAX;
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &bad, g_body, sizeof g_body,
                                     &n) == VIS_ERR_IMAGE,
              "D30 oversized base64 rejected before read");
    }

    {
        char tiny[64];
        check(vis_build_request_body("nvidia/nemotron-3.5-super-vl:free",
                                     "task", &img, tiny, sizeof tiny, &n) ==
              VIS_ERR_BOUNDS,
              "D31 small output buffer rejected");
    }

    /* ================= E. strict plan parser ================= */

    memset(&p, 0xAA, sizeof p);
    check(parse_plan_str("{\"action\":\"click\",\"x\":0.5,\"y\":0.25}", &p) ==
          VIS_OK,
          "E1 normalized click parses");
    check(p.action == VIS_ACTION_CLICK && p.coord == VIS_COORD_NORM &&
          p.nx == 0.5 && p.ny == 0.25 && p.px == 0 && p.py == 0,
          "E2 normalized click fields");
    check(p.text_len == 0u && p.keys_len == 0u,
          "E3 click leaves text and keys empty");
    check(p.risk == VIS_RISK_UNKNOWN, "E3a missing risk defaults unknown");
    check(parse_plan_str("{\"action\":\"done\",\"risk\":\"low\"}", &p) == VIS_OK && p.risk == VIS_RISK_LOW,
          "E3b low risk parsed");
    check(parse_plan_str("{\"risk\":\"high\",\"action\":\"done\"}", &p) == VIS_OK && p.risk == VIS_RISK_HIGH,
          "E3c high risk parsed");
    check(parse_plan_str("{\"action\":\"done\",\"risk\":\"unknown\"}", &p) == VIS_OK && p.risk == VIS_RISK_UNKNOWN,
          "E3d explicit unknown risk parsed");
    check(bad_plan("{\"action\":\"done\",\"risk\":\"safe\"}"), "E3e invalid risk rejected");
    check(bad_plan("{\"action\":\"done\",\"risk\":\"low\",\"risk\":\"high\"}"), "E3f duplicate risk rejected");
    check(bad_plan("{\"action\":\"done\",\"risk\":true}"), "E3g non-string risk rejected");

    check(parse_plan_str("{\"action\":\"click\",\"x\":640,\"y\":360,"
                         "\"coord\":\"px\"}", &p) == VIS_OK,
          "E4 pixel click parses");
    check(p.action == VIS_ACTION_CLICK && p.coord == VIS_COORD_PIXEL &&
          p.px == 640 && p.py == 360 && p.nx == 0.0 && p.ny == 0.0,
          "E5 pixel click fields");

    check(parse_plan_str("{\"action\":\"click\",\"x\":0,\"y\":0,"
                         "\"coord\":\"px\"}", &p) == VIS_OK,
          "E6 zero pixel click accepted");
    check(parse_plan_str("{\"action\":\"click\",\"x\":0,\"y\":1}", &p) ==
          VIS_OK,
          "E7 normalized boundary 0..1 accepted");
    check(parse_plan_str("{\"action\":\"click\",\"x\":0.0,\"y\":1.0,"
                         "\"coord\":\"norm\"}", &p) == VIS_OK,
          "E8 explicit norm accepted");

    check(bad_plan("{\"action\":\"click\",\"x\":1.5,\"y\":0.5}"),
          "E9 normalized x > 1 rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":-0.1,\"y\":0.5}"),
          "E10 normalized x < 0 rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5}"),
          "E11 missing y rejected");
    check(bad_plan("{\"action\":\"click\",\"y\":0.5}"),
          "E12 missing x rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":640.5,\"y\":360,"
                   "\"coord\":\"px\"}"),
          "E13 fractional pixel rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":-1,\"y\":360,"
                   "\"coord\":\"px\"}"),
          "E14 negative pixel rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":100001,\"y\":360,"
                   "\"coord\":\"px\"}"),
          "E15 pixel above cap rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"y\":0.5,"
                   "\"coord\":\"screen\"}"),
          "E16 unknown coord mode rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"y\":0.5,\"z\":1}"),
          "E17 unknown field rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"x\":0.6,\"y\":0.5}"),
          "E18 duplicate x rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"y\":0.5,"
                   "\"coord\":\"norm\",\"coord\":\"px\"}"),
          "E19 duplicate coord rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"y\":0.5,"
                   "\"text\":\"x\"}"),
          "E20 click with text rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":\"0.5\",\"y\":0.5}"),
          "E21 string coordinate rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":true,\"y\":0.5}"),
          "E22 boolean coordinate rejected");

    check(parse_plan_str("{\"action\":\"type\",\"text\":\"hello world\"}",
                         &p) == VIS_OK,
          "E23 type parses");
    check(p.action == VIS_ACTION_TYPE && strcmp(p.text, "hello world") == 0 &&
          p.text_len == 11u && p.text[p.text_len] == '\0',
          "E24 type fields and NUL termination");
    check(parse_plan_str("{\"action\":\"type\",\"text\":\"a\\\"b\\\\c\"}",
                         &p) == VIS_OK &&
          strcmp(p.text, "a\"b\\c") == 0,
          "E25 type escape decoding");
    check(parse_plan_str("{\"action\":\"type\",\"text\":\"caf\\u00e9\"}",
                         &p) == VIS_OK &&
          p.text_len == 5u &&
          memcmp(p.text, "caf\xC3\xA9", 5u) == 0,
          "E26 BMP unicode escape decoded");
    check(parse_plan_str("{\"action\":\"type\","
                         "\"text\":\"\\uD83D\\uDE00\"}", &p) == VIS_OK &&
          p.text_len == 4u &&
          memcmp(p.text, "\xF0\x9F\x98\x80", 4u) == 0,
          "E27 surrogate pair decoded");

    check(bad_plan("{\"action\":\"type\",\"text\":\"\"}"),
          "E28 empty type text rejected");
    check(bad_plan("{\"action\":\"type\"}"),
          "E29 type without text rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"a\\nb\"}"),
          "E30 decoded newline in type rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"a\\tb\"}"),
          "E31 decoded tab in type rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"a\001b\"}"),
          "E32 raw control byte in type rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"a\",\"x\":0.5,"
                   "\"y\":0.5}"),
          "E33 type with coordinates rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"\\uD800\"}"),
          "E34 lone high surrogate rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"\\uDC00\"}"),
          "E35 lone low surrogate rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"\\u0000\"}"),
          "E36 escaped NUL rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"\\uD83Dx\"}"),
          "E37 broken surrogate pair rejected");
    check(bad_plan("{\"action\":\"type\",\"text\":\"\xC3\x28\"}"),
          "E38 invalid UTF-8 rejected");

    check(parse_plan_str("{\"action\":\"press\",\"key\":\"ctrl+s\"}", &p) ==
          VIS_OK,
          "E39 press parses");
    check(p.action == VIS_ACTION_PRESS && strcmp(p.keys, "ctrl+s") == 0 &&
          p.keys_len == 6u && p.keys[p.keys_len] == '\0',
          "E40 press fields and NUL termination");
    check(parse_plan_str("{\"action\":\"press\",\"key\":\"CTRL+SHIFT+S\"}",
                         &p) == VIS_OK,
          "E41 uppercase key combo accepted");
    check(parse_plan_str("{\"action\":\"press\",\"key\":\"a-b_c\"}", &p) ==
          VIS_OK,
          "E42 punctuation in key combo accepted");
    check(bad_plan("{\"action\":\"press\",\"key\":\"ctrl + s\"}"),
          "E43 space in key combo rejected");
    check(bad_plan("{\"action\":\"press\",\"key\":\"\"}"),
          "E44 empty key combo rejected");
    check(bad_plan("{\"action\":\"press\",\"key\":\"a.b\"}"),
          "E45 dot in key combo rejected");
    check(bad_plan("{\"action\":\"press\",\"key\":\"ctrl+s\","
                   "\"text\":\"x\"}"),
          "E46 press with text rejected");
    check(bad_plan("{\"action\":\"press\"}"),
          "E47 press without key rejected");

    {
        char long_key_json[128];
        const char *prefix = "{\"action\":\"press\",\"key\":\"";
        const char *suffix = "\"}";
        size_t plen = strlen(prefix);
        size_t slen = strlen(suffix);
        memcpy(long_key_json, prefix, plen);
        memset(long_key_json + plen, 'a', VIS_KEYS_MAX);
        memcpy(long_key_json + plen + VIS_KEYS_MAX, suffix, slen + 1u);
        check(bad_plan(long_key_json), "E48 overlong key combo rejected");
    }

    check(parse_plan_str("{\"action\":\"done\"}", &p) == VIS_OK &&
          p.action == VIS_ACTION_DONE,
          "E49 done parses");
    check(bad_plan("{\"action\":\"done\",\"text\":\"x\"}"),
          "E50 done with text rejected");
    check(bad_plan("{\"action\":\"done\",\"x\":0.5,\"y\":0.5}"),
          "E51 done with coordinates rejected");

    check(parse_plan_str("{\"action\":\"guide\","
                         "\"text\":\"Click the search box\"}", &p) == VIS_OK,
          "E52 guide without coordinates parses");
    check(p.action == VIS_ACTION_GUIDE &&
          strcmp(p.text, "Click the search box") == 0,
          "E53 guide text field");
    check(parse_plan_str("{\"action\":\"guide\",\"text\":\"Click\","
                         "\"x\":0.5,\"y\":0.1}", &p) == VIS_OK &&
          p.coord == VIS_COORD_NORM && p.nx == 0.5 && p.ny == 0.1,
          "E54 guide normalized coordinates");
    check(parse_plan_str("{\"action\":\"guide\",\"text\":\"Click\","
                         "\"x\":100,\"y\":200,\"coord\":\"px\"}", &p) ==
          VIS_OK &&
          p.coord == VIS_COORD_PIXEL && p.px == 100 && p.py == 200,
          "E55 guide pixel coordinates");
    check(bad_plan("{\"action\":\"guide\",\"text\":\"Click\",\"x\":0.5}"),
          "E56 guide with only x rejected");
    check(bad_plan("{\"action\":\"guide\",\"x\":0.5,\"y\":0.1}"),
          "E57 guide without text rejected");
    check(bad_plan("{\"action\":\"guide\",\"text\":\"\"}"),
          "E58 empty guide text rejected");
    check(bad_plan("{\"action\":\"guide\",\"text\":\"Click\",\"x\":2,"
                   "\"y\":0.1}"),
          "E59 guide out-of-range norm rejected");
    check(bad_plan("{\"action\":\"guide\",\"text\":\"Click\",\"key\":\"a\"}"),
          "E60 guide with key rejected");

    check(bad_plan("{\"action\":\"launch\"}"),
          "E61 unknown action rejected");
    check(bad_plan("{\"action\":1}"), "E62 non-string action rejected");
    check(bad_plan("{}"), "E63 empty object rejected");
    check(bad_plan("{\"x\":0.5,\"y\":0.5}"),
          "E64 object without action rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5,\"y\":0.5,"
                   "\"extra\":null}"),
          "E65 extra null field rejected");

    check(bad_plan(""), "E66 empty input rejected");
    check(bad_plan("   "), "E67 whitespace-only input rejected");
    check(bad_plan("{"), "E68 unclosed object rejected");
    check(bad_plan("}"), "E69 stray brace rejected");
    check(bad_plan("[]"), "E70 array root rejected");
    check(bad_plan("null"), "E71 null root rejected");
    check(bad_plan("\"done\""), "E72 string root rejected");
    check(bad_plan("{\"action\":\"done\""), "E73 missing close rejected");
    check(bad_plan("{\"action\":\"done\",}"),
          "E74 trailing comma rejected");
    check(bad_plan("{\"action\":\"done\"}x"),
          "E75 trailing garbage rejected");
    check(bad_plan("{\"action\":\"done\"}{}"),
          "E76 second document rejected");
    check(bad_plan("{\"action\":\"done\"}  x"),
          "E77 trailing non-space rejected");
    check(bad_plan("{\"action\" \"done\"}"),
          "E78 missing colon rejected");
    check(bad_plan("{\"action\":\"done\" \"x\":1}"),
          "E79 missing comma rejected");
    check(bad_plan("{\"action\":\"done\",,}"),
          "E80 double comma rejected");
    check(bad_plan("{\"action\":\"done\\\"}"),
          "E81 unterminated string rejected");
    check(parse_plan_str("  {\"action\":\"done\"}\r\n\t ", &p) == VIS_OK,
          "E82 leading/trailing whitespace accepted");

    {
        const char raw[] = "{\"action\":\"done\"}\0junk";
        vis_plan_t q;
        check(vis_parse_plan(raw, sizeof raw - 1u, &q) != VIS_OK,
              "E83 embedded NUL rejected");
    }

    check(bad_plan("{\"action\":\"click\",\"x\":01,\"y\":0.5}"),
          "E84 leading-zero number rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":.5,\"y\":0.5}"),
          "E85 missing integer part rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":0.5e,\"y\":0.5}"),
          "E86 incomplete exponent rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":1e309,\"y\":0.5}"),
          "E87 overflow number rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":-,\"y\":0.5}"),
          "E88 bare minus rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":+0.5,\"y\":0.5}"),
          "E89 leading plus rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":NaN,\"y\":0.5}"),
          "E90 NaN token rejected");
    check(bad_plan("{\"action\":\"click\",\"x\":Infinity,\"y\":0.5}"),
          "E91 Infinity token rejected");

    {
        const char *valid =
            "{\"action\":\"click\",\"x\":0.5,\"y\":0.25,\"coord\":\"norm\"}";
        size_t vlen = strlen(valid);
        size_t i;
        int prefixes_ok = 0;
        int mutations = 0;

        for (i = 0u; i < vlen; ++i) {
            vis_plan_t q;
            if (vis_parse_plan(valid, i, &q) == VIS_OK) ++prefixes_ok;
        }
        check(prefixes_ok == 0, "E92 every truncated prefix fails closed");

        for (i = 0u; i < vlen; ++i) {
            char mut[128];
            vis_plan_t q;
            memcpy(mut, valid, vlen + 1u);
            mut[i] = (char)(mut[i] ^ 0x20);
            (void)vis_parse_plan(mut, vlen, &q);
            ++mutations;
        }
        check(mutations == (int)vlen, "E93 byte mutations do not crash");
    }

    check(vis_parse_plan(NULL, 0u, &p) == VIS_ERR_NULL,
          "E94 NULL JSON rejected");
    check(vis_parse_plan("{}", 2u, NULL) == VIS_ERR_NULL,
          "E95 NULL plan output rejected");

    {
        char copy[128];
        const char *s = "{\"action\":\"done\"}";
        memcpy(copy, s, strlen(s) + 1u);
        (void)parse_plan_str(s, &p);
        check(memcmp(copy, s, strlen(s)) == 0,
              "E96 parser does not mutate input");
    }

    memset(&p, 0xAA, sizeof p);
    (void)parse_plan_str("not json", &p);
    check(p.action == VIS_ACTION_NONE, "E97 failed parse zeroes output");

    /* ================= F. completion envelope parser ================= */

    check(parse_resp_str(k_ok_resp, &p) == VIS_OK,
          "F1 OpenRouter envelope parses");
    check(p.action == VIS_ACTION_CLICK && p.nx == 0.5 && p.ny == 0.25,
          "F2 envelope click fields");

    check(parse_resp_str(
              "{\"choices\":[{\"message\":{\"content\":"
              "\"{\\\"action\\\":\\\"press\\\",\\\"key\\\":\\\"ctrl+s\\\"}\""
              "}}]}",
              &p) == VIS_OK &&
          p.action == VIS_ACTION_PRESS && strcmp(p.keys, "ctrl+s") == 0,
          "F3 envelope press content");

    check(parse_resp_str(
              "{\"choices\":[{\"message\":{\"content\":"
              "\"{\\\"action\\\":\\\"done\\\"}\"}},"
              "{\"message\":{\"content\":"
              "\"{\\\"action\\\":\\\"click\\\",\\\"x\\\":0,\\\"y\\\":0}\""
              "}}]}",
              &p) == VIS_OK &&
          p.action == VIS_ACTION_DONE,
          "F4 first choice wins");

    check(parse_resp_str(
              "{\"id\":\"x\",\"object\":\"chat.completion\",\"created\":1,"
              "\"choices\":[{\"index\":0,\"logprobs\":null,"
              "\"message\":{\"role\":\"assistant\",\"refusal\":null,"
              "\"content\":\"{\\\"action\\\":\\\"guide\\\","
              "\\\"text\\\":\\\"Click\\\"}\"},"
              "\"finish_reason\":\"stop\"}],"
              "\"usage\":{\"a\":[1,2,3]}}",
              &p) == VIS_OK &&
          p.action == VIS_ACTION_GUIDE,
          "F5 unknown envelope fields skipped");

    check(bad_resp(""), "F6 empty envelope rejected");
    check(bad_resp("{"), "F7 unclosed envelope rejected");
    check(bad_resp("[]"), "F8 array envelope rejected");
    check(bad_resp("{\"choices\":[]}"), "F9 empty choices rejected");
    check(bad_resp("{\"choices\":[{\"index\":0}]}"),
          "F10 choice without message rejected");
    check(bad_resp("{\"choices\":[{\"message\":{}}]}"),
          "F11 message without content rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":null}}]}"),
          "F12 null content rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":1}}]}"),
          "F13 numeric content rejected");
    check(bad_resp("{\"error\":{\"message\":\"rate limited\"}}"),
          "F14 error envelope without choices rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"not json\"}}]}"),
          "F15 non-JSON content rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"click\\\"}\"}}]}"),
          "F16 schema-invalid content rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"done\\\"}\"}}]} trailing"),
          "F17 trailing envelope bytes rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"done\\\"}\"}}],}"),
          "F18 envelope trailing comma rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"done\\\"}\"}}],"
                   "\"choices\":[]}"),
          "F19 duplicate choices rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"done\\\"}\"},\"message\":{}}]}"),
          "F20 duplicate message rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":"
                   "\"{\\\"action\\\":\\\"done\\\"}\","
                   "\"content\":\"{}\"}}]}"),
          "F21 duplicate content rejected");
    check(bad_resp("{\"choices\":[{\"message\":{\"content\":\"\"}}]}"),
          "F22 empty content rejected");

    {
        char deep[256];
        size_t pos = 0u;
        size_t i;
        const char *pre = "{\"x\":";
        memcpy(deep, pre, strlen(pre));
        pos = strlen(pre);
        for (i = 0u; i < 40u; ++i) deep[pos++] = '[';
        for (i = 0u; i < 40u; ++i) deep[pos++] = ']';
        deep[pos++] = '}';
        deep[pos] = '\0';
        check(bad_resp(deep), "F23 deep nesting rejected");
    }

    check(vis_parse_completion(NULL, 0u, &p) == VIS_ERR_NULL,
          "F24 NULL envelope rejected");
    check(vis_parse_completion("{}", 2u, NULL) == VIS_ERR_NULL,
          "F25 NULL completion output rejected");

    /* ================= G. dry-run transport (no network) ================= */

    cfg = make_cfg();
    img = raw_image();
    memset(g_resp, 0x5A, sizeof g_resp);
    memset(&res, 0xAA, sizeof res);
    st = vis_plan_request(&cfg, "click the search box", &img,
                          g_body, sizeof g_body,
                          g_resp, sizeof g_resp, &res);
    check(st == VIS_OK, "G1 dry run succeeds");
    check(res.request_len > 0u && res.request_len == strlen(g_body),
          "G2 dry run reports request length");
    check(res.response_len == 0u && res.http_status == 0u,
          "G3 dry run makes no HTTP call");
    check(res.plan.action == VIS_ACTION_NONE,
          "G4 dry run returns no invented plan");
    check(has(g_body, "\"model\":\"nvidia/nemotron-3.5-super-vl:free\""),
          "G5 dry run serializes model");
    check(has(g_body, "data:image/png;base64,"),
          "G6 dry run serializes image");
    check(!has(g_body, cfg.api_key),
          "G7 dry run never serializes key");
    check((unsigned char)g_resp[0] == 0x5Au,
          "G8 dry run leaves response buffer untouched");

    {
        vis_image_t bimg;
        memset(&bimg, 0, sizeof bimg);
        bimg.png_b64 = g_b64;
        bimg.png_b64_len = strlen(g_b64);
        st = vis_plan_request(&cfg, "task", &bimg,
                              g_body, sizeof g_body,
                              g_resp, sizeof g_resp, &res);
        check(st == VIS_OK && has(g_body, g_b64),
              "G9 dry run accepts pre-encoded base64");
    }

    cfg = make_cfg();
    cfg.api_key = NULL;
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G10 NULL key rejected");
    cfg.api_key = "";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G11 empty key rejected");
    cfg.api_key = "bad key";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G12 space in key rejected");
    cfg.api_key = "bad\r\nkey";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G13 CRLF in key rejected");
    memset(g_long_key, 'a', VIS_KEY_MAX);
    g_long_key[VIS_KEY_MAX] = '\0';
    cfg.api_key = g_long_key;
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G14 overlong key rejected");

    cfg = make_cfg();
    cfg.model = NULL;
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_MODEL,
          "G15 NULL model rejected");
    cfg.model = "nvidia/nemotron-3.5-super-vl";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_MODEL,
          "G16 model without :free rejected");
    cfg.model = "vendor/model:free";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_MODEL,
          "G17 unknown :free model rejected");
    cfg.model = "nvidia/nemotron-3.5-super-vl:free ";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_MODEL,
          "G18 trailing space in model rejected");

    cfg = make_cfg();
    check(vis_plan_request(&cfg, "task", NULL, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_NULL,
          "G19 NULL image pointer rejected");
    {
        vis_image_t none;
        memset(&none, 0, sizeof none);
        check(vis_plan_request(&cfg, "task", &none, g_body, sizeof g_body,
                               g_resp, sizeof g_resp, &res) == VIS_ERR_IMAGE,
              "G20 empty image rejected");
    }
    check(vis_plan_request(&cfg, NULL, &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_NULL,
          "G21 NULL task rejected");
    check(vis_plan_request(&cfg, "", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_PROMPT,
          "G22 empty task rejected");
    memset(g_big, 'a', VIS_PROMPT_MAX);
    g_big[VIS_PROMPT_MAX] = '\0';
    check(vis_plan_request(&cfg, g_big, &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_PROMPT,
          "G23 overlong task rejected");
    check(vis_plan_request(&cfg, "\xC3\x28", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_PROMPT,
          "G24 invalid UTF-8 task rejected");

    check(vis_plan_request(NULL, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_NULL,
          "G25 NULL config rejected");
    check(vis_plan_request(&cfg, "task", &img, NULL, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_NULL,
          "G26 NULL request buffer rejected");
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           NULL, sizeof g_resp, &res) == VIS_ERR_NULL,
          "G27 NULL response buffer rejected");
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, NULL) == VIS_ERR_NULL,
          "G28 NULL result rejected");

    {
        char tiny[64];
        check(vis_plan_request(&cfg, "task", &img, tiny, sizeof tiny,
                               g_resp, sizeof g_resp, &res) == VIS_ERR_BOUNDS,
              "G29 small request buffer rejected");
        check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                               tiny, 0u, &res) == VIS_ERR_BOUNDS,
              "G30 zero response cap rejected");
    }

    st = vis_plan_request(&cfg, "task", &img,
                          g_body, sizeof g_body + 100000u,
                          g_resp, sizeof g_resp + 100000u, &res);
    check(st == VIS_OK, "G31 oversized caps clamped to hard limits");

    /* Fail-closed before any socket is opened, even with dry_run disabled. */
    cfg = make_cfg();
    cfg.dry_run = false;
    cfg.api_key = NULL;
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_KEY,
          "G32 network path fails closed on bad key");
    cfg = make_cfg();
    cfg.dry_run = false;
    cfg.model = "vendor/model:free";
    check(vis_plan_request(&cfg, "task", &img, g_body, sizeof g_body,
                           g_resp, sizeof g_resp, &res) == VIS_ERR_MODEL,
          "G33 network path fails closed on bad model");
    cfg = make_cfg();
    cfg.dry_run = false;
    {
        vis_image_t none;
        memset(&none, 0, sizeof none);
        check(vis_plan_request(&cfg, "task", &none, g_body, sizeof g_body,
                               g_resp, sizeof g_resp, &res) == VIS_ERR_IMAGE,
              "G34 network path fails closed on bad image");
    }

    {
        const char *day = "{\"error\":{\"metadata\":{\"limit_source\":\"openrouter_free_tier_per_day\"}}}";
        const char *minute = "{\"error\":{\"metadata\":{\"limit_source\":\"openrouter_free_tier_per_minute\"}}}";
        const char *upstream = "{\"error\":{\"metadata\":{\"limit_source\":\"upstream_provider_shared_pool\"}}}";
        const char *duplicate = "{\"error\":{},\"error\":{\"metadata\":{\"limit_source\":\"openrouter_free_tier_per_day\"}}}";
        check(vis_classify_limit(day, strlen(day)) == VIS_LIMIT_FREE_DAY, "daily limit classified");
        check(vis_classify_limit(minute, strlen(minute)) == VIS_LIMIT_FREE_MINUTE, "minute limit classified");
        check(vis_classify_limit(upstream, strlen(upstream)) == VIS_LIMIT_UPSTREAM, "upstream limit classified");
        check(vis_classify_limit(duplicate, strlen(duplicate)) == VIS_LIMIT_UNKNOWN, "duplicate error rejected");
        check(vis_classify_limit(day, strlen(day) - 1u) == VIS_LIMIT_UNKNOWN, "truncated error rejected");
    }

    printf("SUMMARY: %d/%d PASS, %d FAIL\n",
           g_total - g_failed, g_total, g_failed);
    return g_failed == 0 ? 0 : 1;
}
