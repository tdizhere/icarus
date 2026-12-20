/*
 * memory.c - bounded zero-heap flat-file memory (TKT-024).
 *
 * Every buffer is caller-owned or stack-local; no dynamic allocation and no
 * database dependency. Parsing is fail-closed: a malformed or oversized line
 * is skipped, an oversized file is refused outright, and every copy is
 * length-checked before it happens.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "memory.h"

#define MEM_READ_CHUNK   4096u
#define MEM_WRITE_CHUNK  8192u

#define MEM_FILE_HEADER \
    "# Icarus memory - flat file, zero database, 5 MB cap\n" \
    "# format 1: pref/proc bullet lines\n"

/* ---------------- validation helpers ---------------- */

static char mem_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool mem_is_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

/*
 * Normalize a key/name into out: lowercase [a-z0-9_.-], first char
 * alphanumeric, 1..out_chars-1 bytes. In-place calls are safe.
 */
static bool mem_norm_key(const char *in, char *out, size_t out_chars)
{
    size_t n = 0;
    if (!in || !out || out_chars < 2u) return false;
    for (;;) {
        char c = mem_lower(in[n]);
        bool ok;
        if (c == '\0') break;
        ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
             c == '_' || c == '-' || c == '.';
        if (!ok) return false;
        if (n + 1u >= out_chars) return false;
        out[n] = c;
        ++n;
    }
    if (n == 0u || !mem_is_alnum(out[0])) return false;
    out[n] = '\0';
    return true;
}

/*
 * Trim ASCII spaces from a span and copy it if every byte is printable and
 * no forbidden separator appears. Empty results are rejected unless allowed.
 */
static bool mem_span_copy(char *dst, size_t dst_chars,
                          const char *src, size_t src_len,
                          char forbid, bool allow_empty)
{
    size_t begin = 0u;
    size_t end = src_len;
    size_t n;
    size_t i;

    if (!dst || !src || dst_chars < 2u) return false;
    while (begin < end && src[begin] == ' ') ++begin;
    while (end > begin && src[end - 1u] == ' ') --end;
    n = end - begin;
    if (n == 0u && !allow_empty) return false;
    if (n + 1u > dst_chars) return false;
    for (i = 0u; i < n; ++i) {
        unsigned char c = (unsigned char)src[begin + i];
        if (c < 0x20u || c > 0x7eu) return false;
        if (forbid != '\0' && (char)c == forbid) return false;
        dst[i] = (char)c;
    }
    dst[n] = '\0';
    return true;
}

/*
 * Paths must be short enough to append ".tmp", printable ASCII, wildcard
 * free, and must not contain a ".." path component.
 */
static bool mem_valid_path(const char *path)
{
    size_t n = 0u;
    size_t i;

    if (!path) return false;
    while (path[n] != '\0') {
        unsigned char c = (unsigned char)path[n];
        if (c < 0x20u || c > 0x7eu) return false;
        if (c == '*' || c == '?') return false;
        if (n + 5u >= MEM_MAX_PATH_CHARS) return false;
        ++n;
    }
    if (n == 0u) return false;
    if (n + 5u >= MEM_MAX_PATH_CHARS) return false;
    for (i = 0u; i + 1u < n; ++i) {
        if (path[i] == '.' && path[i + 1u] == '.') {
            bool at_start = (i == 0u) || path[i - 1u] == '/' ||
                            path[i - 1u] == '\\';
            bool at_end = (i + 2u == n) || path[i + 2u] == '/' ||
                          path[i + 2u] == '\\';
            if (at_start && at_end) return false;
        }
    }
    return true;
}

/* ---------------- bounded SkillTrie ---------------- */

static int mem_trie_slot(char c)
{
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '0' && c <= '9') return 26 + (c - '0');
    if (c == '_') return 36;
    if (c == '-') return 37;
    if (c == '.') return 38;
    return -1;
}

static void mem_trie_node_clear(mem_trie_node_t *node)
{
    size_t a;
    for (a = 0u; a < MEM_TRIE_ALPHABET; ++a) node->child[a] = -1;
    node->proc = -1;
}

static void mem_trie_reset(mem_store_t *s)
{
    size_t i;
    for (i = 0u; i < MEM_TRIE_NODES; ++i) mem_trie_node_clear(&s->trie[i]);
    s->trie_used = 1;
}

/* Insert a validated lowercase name. Fails closed when nodes run out. */
static bool mem_trie_insert(mem_store_t *s, const char *name, size_t proc_idx)
{
    int16_t node = 0;
    const char *p;

    if (!s || !name || proc_idx >= MEM_MAX_PROCS) return false;
    for (p = name; *p != '\0'; ++p) {
        int slot = mem_trie_slot(*p);
        int16_t next;
        if (slot < 0) return false;
        next = s->trie[node].child[slot];
        if (next < 0) {
            if (s->trie_used >= (int16_t)MEM_TRIE_NODES) return false;
            next = s->trie_used;
            mem_trie_node_clear(&s->trie[next]);
            s->trie_used = (int16_t)(next + 1);
            s->trie[node].child[slot] = next;
        }
        node = next;
    }
    if (s->trie[node].proc >= 0) return false;
    s->trie[node].proc = (int16_t)proc_idx;
    return true;
}

/* Exact-match lookup. Returns -1 when absent or when the trie is unusable. */
static int mem_trie_find(const mem_store_t *s, const char *name)
{
    int16_t node = 0;
    const char *p;

    if (!s || !name) return -1;
    if (s->trie_used <= 0 || s->trie_used > (int16_t)MEM_TRIE_NODES) return -1;
    for (p = name; *p != '\0'; ++p) {
        int slot = mem_trie_slot(*p);
        if (slot < 0) return -1;
        node = s->trie[node].child[slot];
        if (node <= 0 || node >= s->trie_used) return -1;
    }
    if (s->trie[node].proc < 0) return -1;
    return s->trie[node].proc;
}

static bool mem_trie_rebuild(mem_store_t *s)
{
    size_t i;
    mem_trie_reset(s);
    for (i = 0u; i < s->proc_count; ++i) {
        if (!mem_trie_insert(s, s->procs[i].name, i)) return false;
    }
    return true;
}

/* ---------------- store lifecycle ---------------- */

static void mem_clear_entries(mem_store_t *s)
{
    memset(s->prefs, 0, sizeof s->prefs);
    memset(s->procs, 0, sizeof s->procs);
    s->pref_count = 0u;
    s->proc_count = 0u;
    s->seq = 0u;
    s->bytes_on_disk = 0u;
    s->parse_skips = 0u;
    mem_trie_reset(s);
}

void mem_clear(mem_store_t *s)
{
    if (!s) return;
    mem_clear_entries(s);
    s->loaded = false;
    s->dirty = true;
}

mem_status_t mem_init(mem_store_t *s, const char *path)
{
    size_t len;

    if (!s || !path) return MEM_ERR_NULL;
    if (!mem_valid_path(path)) return MEM_ERR_PATH;
    len = strlen(path);
    memset(s, 0, sizeof *s);
    memcpy(s->path, path, len + 1u);
    mem_clear_entries(s);
    s->loaded = false;
    s->dirty = false;
    return MEM_OK;
}

const char *mem_status_name(mem_status_t st)
{
    switch (st) {
    case MEM_OK:          return "ok";
    case MEM_ERR_NULL:    return "null";
    case MEM_ERR_PATH:    return "path";
    case MEM_ERR_IO:      return "io";
    case MEM_ERR_TOO_BIG: return "too_big";
    case MEM_ERR_FULL:    return "full";
    case MEM_ERR_INVALID: return "invalid";
    case MEM_ERR_SPACE:   return "space";
    case MEM_ERR_STATE:   return "state";
    default:              return "unknown";
    }
}

/* ---------------- serialization ---------------- */

typedef struct {
    FILE  *f;      /* NULL = size-only pass */
    size_t len;
    bool   failed;
} mem_sink_t;

static void mem_sink_put(mem_sink_t *k, const char *text, size_t n)
{
    if (k->failed) return;
    if (n > MEM_MAX_FILE_BYTES || k->len > MEM_MAX_FILE_BYTES - n) {
        k->failed = true;
        return;
    }
    if (k->f && n > 0u && fwrite(text, 1u, n, k->f) != n) {
        k->failed = true;
        return;
    }
    k->len += n;
}

static const char *mem_state_token(mem_proc_state_t state)
{
    switch (state) {
    case MEM_PROC_DRAFT:      return "draft";
    case MEM_PROC_ACTIVE:     return "active";
    case MEM_PROC_DEPRECATED: return "deprecated";
    default:                  return "draft";
    }
}

static void mem_emit_pref(mem_sink_t *k, const mem_pref_t *p)
{
    char line[MEM_MAX_LINE_CHARS];
    int n = snprintf(line, sizeof line, "- pref: %s = %s\n", p->key, p->value);
    if (n < 0 || (size_t)n >= sizeof line) {
        k->failed = true;
        return;
    }
    mem_sink_put(k, line, (size_t)n);
}

static void mem_emit_proc(mem_sink_t *k, const mem_proc_t *p)
{
    char line[MEM_MAX_LINE_CHARS];
    size_t i;
    int n = snprintf(line, sizeof line, "- proc: %s [%s] ok=%u fail=%u :: ",
                     p->name, mem_state_token(p->state),
                     (unsigned)p->successes, (unsigned)p->failures);
    if (n < 0 || (size_t)n >= sizeof line) {
        k->failed = true;
        return;
    }
    mem_sink_put(k, line, (size_t)n);
    for (i = 0u; i < p->step_count && i < MEM_MAX_STEPS; ++i) {
        if (i > 0u) mem_sink_put(k, " > ", 3u);
        mem_sink_put(k, p->steps[i], strlen(p->steps[i]));
    }
    mem_sink_put(k, "\n", 1u);
}

static void mem_emit_all(mem_sink_t *k, const mem_store_t *s)
{
    size_t i;

    mem_sink_put(k, MEM_FILE_HEADER, sizeof MEM_FILE_HEADER - 1u);
    for (i = 0u; i < s->pref_count && i < MEM_MAX_PREFS; ++i) {
        mem_emit_pref(k, &s->prefs[i]);
    }
    for (i = 0u; i < s->proc_count && i < MEM_MAX_PROCS; ++i) {
        mem_emit_proc(k, &s->procs[i]);
    }
}

size_t mem_serialized_size(const mem_store_t *s)
{
    mem_sink_t k;
    if (!s) return 0u;
    k.f = NULL;
    k.len = 0u;
    k.failed = false;
    mem_emit_all(&k, s);
    return k.failed ? 0u : k.len;
}

mem_status_t mem_save(mem_store_t *s)
{
    char tmp[MEM_MAX_PATH_CHARS];
    char buf[MEM_WRITE_CHUNK];
    mem_sink_t k;
    FILE *f;
    size_t need;
    size_t plen;

    if (!s) return MEM_ERR_NULL;
    if (!mem_valid_path(s->path)) return MEM_ERR_PATH;
    need = mem_serialized_size(s);
    if (need == 0u || need > MEM_MAX_FILE_BYTES) return MEM_ERR_TOO_BIG;

    plen = strlen(s->path);
    if (plen + 5u > sizeof tmp) return MEM_ERR_PATH;
    memcpy(tmp, s->path, plen);
    memcpy(tmp + plen, ".tmp", 5u); /* includes the terminating NUL */

    f = fopen(tmp, "wb");
    if (!f) return MEM_ERR_IO;
    if (setvbuf(f, buf, _IOFBF, sizeof buf) != 0) {
        (void)fclose(f);
        (void)remove(tmp);
        return MEM_ERR_IO;
    }
    k.f = f;
    k.len = 0u;
    k.failed = false;
    mem_emit_all(&k, s);
    if (k.failed || fflush(f) != 0 || ferror(f)) {
        (void)fclose(f);
        (void)remove(tmp);
        return MEM_ERR_IO;
    }
    if (fclose(f) != 0) {
        (void)remove(tmp);
        return MEM_ERR_IO;
    }

    /* Replace the destination only after the temp file is complete. */
    if (!MoveFileExA(tmp, s->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)remove(tmp);
        return MEM_ERR_IO;
    }
    s->bytes_on_disk = k.len;
    s->dirty = false;
    return MEM_OK;
}

/* ---------------- parsing ---------------- */

typedef struct {
    FILE  *f;
    char   buf[MEM_READ_CHUNK];
    size_t pos;
    size_t len;
    bool   io_error;
} mem_reader_t;

static int mem_reader_getc(mem_reader_t *r)
{
    if (r->pos >= r->len) {
        r->len = fread(r->buf, 1u, sizeof r->buf, r->f);
        r->pos = 0u;
        if (r->len == 0u) {
            if (ferror(r->f)) r->io_error = true;
            return -1;
        }
    }
    return (unsigned char)r->buf[r->pos++];
}

/* 1 = line read, 0 = clean EOF, -1 = read error. */
static int mem_read_line(mem_reader_t *r, char *line, size_t cap,
                         size_t *out_len, bool *out_toolong)
{
    size_t n = 0u;
    bool any = false;
    bool toolong = false;

    for (;;) {
        int c = mem_reader_getc(r);
        if (c < 0) {
            if (r->io_error) return -1;
            break;
        }
        any = true;
        if (c == '\n') break;
        if (c == '\r') continue;
        if (c == 0) { /* embedded NUL: never trusted */
            toolong = true;
            continue;
        }
        if (n + 1u < cap) {
            line[n++] = (char)c;
        } else {
            toolong = true;
        }
    }
    if (!any) return 0;
    line[n] = '\0';
    *out_len = n;
    *out_toolong = toolong;
    return 1;
}

static const char *mem_skip_spaces(const char *p)
{
    while (*p == ' ') ++p;
    return p;
}

static bool mem_span_eq(const char *p, size_t len, const char *word)
{
    size_t wlen = strlen(word);
    return len == wlen && strncmp(p, word, wlen) == 0;
}

static bool mem_parse_state(const char *p, size_t len, mem_proc_state_t *out)
{
    if (mem_span_eq(p, len, "draft")) {
        *out = MEM_PROC_DRAFT;
        return true;
    }
    if (mem_span_eq(p, len, "active")) {
        *out = MEM_PROC_ACTIVE;
        return true;
    }
    if (mem_span_eq(p, len, "deprecated")) {
        *out = MEM_PROC_DEPRECATED;
        return true;
    }
    return false;
}

static bool mem_parse_count(const char *p, const char **end, unsigned *out)
{
    unsigned value = 0u;
    size_t digits = 0u;

    while (*p >= '0' && *p <= '9') {
        value = value * 10u + (unsigned)(*p - '0');
        ++p;
        ++digits;
        if (digits > 3u || value > 255u) return false;
    }
    if (digits == 0u) return false;
    *end = p;
    *out = value;
    return true;
}

static mem_pref_t *mem_pref_find(mem_store_t *s, const char *norm_key)
{
    size_t i;
    for (i = 0u; i < s->pref_count && i < MEM_MAX_PREFS; ++i) {
        if (strcmp(s->prefs[i].key, norm_key) == 0) return &s->prefs[i];
    }
    return NULL;
}

static size_t mem_pref_evict_index(const mem_store_t *s)
{
    size_t i;
    size_t best = 0u;
    for (i = 1u; i < s->pref_count && i < MEM_MAX_PREFS; ++i) {
        if (s->prefs[i].last_seq < s->prefs[best].last_seq) best = i;
    }
    return best;
}

/* Insert or update. evict=true picks an LRU victim; false skips (load path). */
static bool mem_pref_upsert(mem_store_t *s, const char *norm_key,
                            const char *value, bool evict)
{
    mem_pref_t *p = mem_pref_find(s, norm_key);
    size_t len = strlen(value);

    if (p) {
        memcpy(p->value, value, len + 1u);
        p->last_seq = ++s->seq;
        s->dirty = true;
        return true;
    }
    if (s->pref_count >= MEM_MAX_PREFS) {
        if (!evict) return false;
        p = &s->prefs[mem_pref_evict_index(s)];
        memset(p, 0, sizeof *p);
    } else {
        p = &s->prefs[s->pref_count];
        memset(p, 0, sizeof *p);
        ++s->pref_count;
    }
    memcpy(p->key, norm_key, strlen(norm_key) + 1u);
    memcpy(p->value, value, len + 1u);
    p->uses = 0u;
    p->last_seq = ++s->seq;
    s->dirty = true;
    return true;
}

static bool mem_parse_pref_line(mem_store_t *s, const char *p)
{
    const char *key_start = p;
    const char *key_end = p;
    const char *eq;
    const char *value_start;
    char raw_key[MEM_MAX_KEY_CHARS];
    char key[MEM_MAX_KEY_CHARS];
    char value[MEM_MAX_VALUE_CHARS];
    size_t key_len;

    while (*key_end != '\0' && *key_end != '=') ++key_end;
    if (*key_end != '=') return false;
    eq = key_end;
    while (key_end > key_start && key_end[-1] == ' ') --key_end;
    key_len = (size_t)(key_end - key_start);
    if (key_len == 0u || key_len >= sizeof raw_key) return false;
    memcpy(raw_key, key_start, key_len);
    raw_key[key_len] = '\0';
    if (!mem_norm_key(raw_key, key, sizeof key)) return false;

    value_start = eq + 1;
    if (!mem_span_copy(value, sizeof value, value_start, strlen(value_start),
                       '\0', false)) {
        return false;
    }
    return mem_pref_upsert(s, key, value, false);
}

static mem_proc_t *mem_proc_find(mem_store_t *s, const char *norm_name)
{
    size_t i;
    for (i = 0u; i < s->proc_count && i < MEM_MAX_PROCS; ++i) {
        if (strcmp(s->procs[i].name, norm_name) == 0) return &s->procs[i];
    }
    return NULL;
}

static bool mem_proc_store_parsed(mem_store_t *s, const char *norm_name,
                                  char steps[MEM_MAX_STEPS][MEM_MAX_STEP_CHARS],
                                  size_t step_count, mem_proc_state_t state,
                                  unsigned successes, unsigned failures)
{
    mem_proc_t *p = mem_proc_find(s, norm_name);
    size_t i;

    if (!p) {
        if (s->proc_count >= MEM_MAX_PROCS) return false;
        p = &s->procs[s->proc_count];
        memset(p, 0, sizeof *p);
        memcpy(p->name, norm_name, strlen(norm_name) + 1u);
        if (!mem_trie_insert(s, norm_name, s->proc_count)) {
            memset(p, 0, sizeof *p);
            return false;
        }
        ++s->proc_count;
    }
    memset(p->steps, 0, sizeof p->steps);
    for (i = 0u; i < step_count; ++i) {
        memcpy(p->steps[i], steps[i], strlen(steps[i]) + 1u);
    }
    p->step_count = (uint8_t)step_count;
    p->cursor = 0u;
    p->successes = (uint8_t)successes;
    p->failures = (uint8_t)failures;
    p->state = state;
    p->last_seq = ++s->seq;
    s->dirty = true;
    return true;
}

static bool mem_parse_proc_line(mem_store_t *s, const char *p)
{
    char name[MEM_MAX_KEY_CHARS];
    char norm_name[MEM_MAX_KEY_CHARS];
    char steps[MEM_MAX_STEPS][MEM_MAX_STEP_CHARS];
    mem_proc_state_t state = MEM_PROC_DRAFT;
    unsigned successes = 0u;
    unsigned failures = 0u;
    size_t name_len = 0u;
    size_t step_count = 0u;
    const char *tok = p;

    while (*tok != '\0' && *tok != ' ' && *tok != '[') {
        if (name_len + 1u >= sizeof name) return false;
        name[name_len++] = *tok++;
    }
    if (name_len == 0u) return false;
    name[name_len] = '\0';
    if (!mem_norm_key(name, norm_name, sizeof norm_name)) return false;

    tok = mem_skip_spaces(tok);
    if (*tok == '[') {
        const char *end = tok + 1;
        while (*end != '\0' && *end != ']') ++end;
        if (*end != ']') return false;
        if (!mem_parse_state(tok + 1, (size_t)(end - tok - 1), &state))
            return false;
        tok = mem_skip_spaces(end + 1);
    }

    while (*tok == 'o' || *tok == 'f') {
        if (strncmp(tok, "ok=", 3) == 0) {
            if (!mem_parse_count(tok + 3, &tok, &successes)) return false;
        } else if (strncmp(tok, "fail=", 5) == 0) {
            if (!mem_parse_count(tok + 5, &tok, &failures)) return false;
        } else {
            return false;
        }
        tok = mem_skip_spaces(tok);
    }

    if (tok[0] != ':' || tok[1] != ':') return false;
    tok = mem_skip_spaces(tok + 2);

    for (;;) {
        const char *sep = tok;
        const char *start = tok;
        const char *end;
        while (*sep != '\0' && *sep != '>') ++sep;
        end = sep;
        while (start < end && *start == ' ') ++start;
        while (end > start && end[-1] == ' ') --end;
        if (end == start) return false;
        if (step_count >= MEM_MAX_STEPS) return false;
        if (!mem_span_copy(steps[step_count], sizeof steps[0],
                           start, (size_t)(end - start), '>', false)) {
            return false;
        }
        ++step_count;
        if (*sep != '>') break;
        tok = mem_skip_spaces(sep + 1);
    }
    if (step_count == 0u) return false;

    return mem_proc_store_parsed(s, norm_name, steps, step_count, state,
                                 successes, failures);
}

/* true = recognized/ignorable line, false = malformed (counted as skipped). */
static bool mem_parse_line(mem_store_t *s, const char *line)
{
    const char *p = line;

    if (p[0] == '\0' || p[0] == '#') return true;
    if (p[0] != '-') return false;
    p = mem_skip_spaces(p + 1);
    if (strncmp(p, "pref:", 5) == 0) {
        return mem_parse_pref_line(s, mem_skip_spaces(p + 5));
    }
    if (strncmp(p, "proc:", 5) == 0) {
        return mem_parse_proc_line(s, mem_skip_spaces(p + 5));
    }
    return false;
}

mem_status_t mem_load(mem_store_t *s)
{
    char line[MEM_MAX_LINE_CHARS];
    char buf[MEM_READ_CHUNK];
    mem_reader_t reader;
    FILE *f;
    long size;
    unsigned skipped = 0u;

    if (!s) return MEM_ERR_NULL;
    if (!mem_valid_path(s->path)) return MEM_ERR_PATH;

    f = fopen(s->path, "rb");
    if (!f) {
        if (errno == ENOENT) {
            mem_clear_entries(s);
            s->loaded = true;
            s->dirty = false;
            return MEM_OK;
        }
        return MEM_ERR_IO;
    }
    if (setvbuf(f, buf, _IOFBF, sizeof buf) != 0) {
        (void)fclose(f);
        return MEM_ERR_IO;
    }
    if (fseek(f, 0L, SEEK_END) != 0) {
        (void)fclose(f);
        return MEM_ERR_IO;
    }
    size = ftell(f);
    if (size < 0L) {
        (void)fclose(f);
        return MEM_ERR_IO;
    }
    if ((unsigned long long)size > (unsigned long long)MEM_MAX_FILE_BYTES) {
        (void)fclose(f);
        return MEM_ERR_TOO_BIG; /* store intentionally untouched */
    }
    if (fseek(f, 0L, SEEK_SET) != 0) {
        (void)fclose(f);
        return MEM_ERR_IO;
    }

    mem_clear_entries(s);
    reader.f = f;
    reader.pos = 0u;
    reader.len = 0u;
    reader.io_error = false;

    for (;;) {
        size_t len = 0u;
        bool toolong = false;
        int rc = mem_read_line(&reader, line, sizeof line, &len, &toolong);
        if (rc < 0) {
            (void)fclose(f);
            mem_clear_entries(s);
            return MEM_ERR_IO;
        }
        if (rc == 0) break;
        if (toolong || !mem_parse_line(s, line)) ++skipped;
    }
    (void)fclose(f);

    s->bytes_on_disk = (size_t)size;
    s->parse_skips = skipped;
    s->loaded = true;
    s->dirty = false;
    return MEM_OK;
}

/* ---------------- preferences ---------------- */

mem_status_t mem_set_pref(mem_store_t *s, const char *key, const char *value)
{
    char norm_key[MEM_MAX_KEY_CHARS];
    char norm_value[MEM_MAX_VALUE_CHARS];

    if (!s || !key || !value) return MEM_ERR_NULL;
    if (!mem_norm_key(key, norm_key, sizeof norm_key)) return MEM_ERR_INVALID;
    if (!mem_span_copy(norm_value, sizeof norm_value, value, strlen(value),
                       '\0', false)) {
        return MEM_ERR_INVALID;
    }
    return mem_pref_upsert(s, norm_key, norm_value, true) ? MEM_OK
                                                         : MEM_ERR_FULL;
}

bool mem_get_pref(mem_store_t *s, const char *key, char *out, size_t out_chars)
{
    char norm_key[MEM_MAX_KEY_CHARS];
    mem_pref_t *p;
    size_t len;

    if (!s || !key) return false;
    if (!mem_norm_key(key, norm_key, sizeof norm_key)) return false;
    p = mem_pref_find(s, norm_key);
    if (!p) return false;
    len = strlen(p->value);
    if (!out || out_chars < len + 1u) return false;
    memcpy(out, p->value, len + 1u);
    if (p->uses < 0xFFFFFFFFu) ++p->uses;
    p->last_seq = ++s->seq;
    return true;
}

bool mem_has_pref(const mem_store_t *s, const char *key)
{
    char norm_key[MEM_MAX_KEY_CHARS];
    size_t i;

    if (!s || !key) return false;
    if (!mem_norm_key(key, norm_key, sizeof norm_key)) return false;
    for (i = 0u; i < s->pref_count && i < MEM_MAX_PREFS; ++i) {
        if (strcmp(s->prefs[i].key, norm_key) == 0) return true;
    }
    return false;
}

bool mem_remove_pref(mem_store_t *s, const char *key)
{
    char norm_key[MEM_MAX_KEY_CHARS];
    size_t i;

    if (!s || !key) return false;
    if (!mem_norm_key(key, norm_key, sizeof norm_key)) return false;
    for (i = 0u; i < s->pref_count && i < MEM_MAX_PREFS; ++i) {
        if (strcmp(s->prefs[i].key, norm_key) != 0) continue;
        if (i + 1u < s->pref_count) {
            s->prefs[i] = s->prefs[s->pref_count - 1u];
        }
        memset(&s->prefs[s->pref_count - 1u], 0, sizeof s->prefs[0]);
        --s->pref_count;
        s->dirty = true;
        return true;
    }
    return false;
}

/* ---------------- procedures ---------------- */

mem_status_t mem_learn_proc(mem_store_t *s, const char *name,
                            const char *const *steps, size_t step_count)
{
    char norm_name[MEM_MAX_KEY_CHARS];
    char validated[MEM_MAX_STEPS][MEM_MAX_STEP_CHARS];
    mem_proc_t *p;
    size_t i;

    if (!s || !name || !steps) return MEM_ERR_NULL;
    if (!mem_norm_key(name, norm_name, sizeof norm_name)) return MEM_ERR_INVALID;
    if (step_count == 0u || step_count > MEM_MAX_STEPS) return MEM_ERR_INVALID;

    for (i = 0u; i < step_count; ++i) {
        if (!steps[i]) return MEM_ERR_NULL;
        if (!mem_span_copy(validated[i], sizeof validated[0],
                           steps[i], strlen(steps[i]), '>', false)) {
            return MEM_ERR_INVALID;
        }
    }

    p = mem_proc_find(s, norm_name);
    if (p) {
        /* New revision: steps replaced, lifecycle restarts at DRAFT. */
        memset(p->steps, 0, sizeof p->steps);
        for (i = 0u; i < step_count; ++i) {
            memcpy(p->steps[i], validated[i], strlen(validated[i]) + 1u);
        }
        p->step_count = (uint8_t)step_count;
        p->cursor = 0u;
        p->successes = 0u;
        p->failures = 0u;
        p->state = MEM_PROC_DRAFT;
        p->last_seq = ++s->seq;
        s->dirty = true;
        return MEM_OK;
    }

    if (s->proc_count >= MEM_MAX_PROCS) return MEM_ERR_FULL;
    p = &s->procs[s->proc_count];
    memset(p, 0, sizeof *p);
    memcpy(p->name, norm_name, strlen(norm_name) + 1u);
    for (i = 0u; i < step_count; ++i) {
        memcpy(p->steps[i], validated[i], strlen(validated[i]) + 1u);
    }
    p->step_count = (uint8_t)step_count;
    p->cursor = 0u;
    p->successes = 0u;
    p->failures = 0u;
    p->state = MEM_PROC_DRAFT;
    p->last_seq = ++s->seq;

    if (!mem_trie_insert(s, norm_name, s->proc_count)) {
        memset(p, 0, sizeof *p);
        return MEM_ERR_FULL;
    }
    ++s->proc_count;
    s->dirty = true;
    return MEM_OK;
}

mem_status_t mem_get_proc(const mem_store_t *s, const char *name,
                          const mem_proc_t **out)
{
    char norm_name[MEM_MAX_KEY_CHARS];
    int idx;

    if (out) *out = NULL;
    if (!s || !name || !out) return MEM_ERR_NULL;
    if (!mem_norm_key(name, norm_name, sizeof norm_name)) return MEM_ERR_INVALID;
    idx = mem_trie_find(s, norm_name);
    if (idx < 0 || (size_t)idx >= s->proc_count) return MEM_ERR_INVALID;
    if (strcmp(s->procs[idx].name, norm_name) != 0) return MEM_ERR_INVALID;
    *out = &s->procs[idx];
    return MEM_OK;
}

mem_status_t mem_proc_next_step(mem_store_t *s, const char *name,
                                char *out, size_t out_chars)
{
    const mem_proc_t *p = NULL;
    mem_status_t st = mem_get_proc(s, name, &p);
    size_t len;

    if (st != MEM_OK) return st;
    if (p->state == MEM_PROC_DEPRECATED) return MEM_ERR_STATE;
    if (p->cursor >= p->step_count || p->step_count > MEM_MAX_STEPS)
        return MEM_ERR_STATE;
    len = strlen(p->steps[p->cursor]);
    if (!out || out_chars < len + 1u) return MEM_ERR_SPACE;
    memcpy(out, p->steps[p->cursor], len + 1u);
    return MEM_OK;
}

mem_status_t mem_proc_record(mem_store_t *s, const char *name, bool success)
{
    char norm_name[MEM_MAX_KEY_CHARS];
    mem_proc_t *p;

    if (!s || !name) return MEM_ERR_NULL;
    if (!mem_norm_key(name, norm_name, sizeof norm_name)) return MEM_ERR_INVALID;
    p = mem_proc_find(s, norm_name);
    if (!p) return MEM_ERR_INVALID;
    if (p->state == MEM_PROC_DEPRECATED) return MEM_ERR_STATE;
    if (p->step_count == 0u || p->step_count > MEM_MAX_STEPS)
        return MEM_ERR_STATE;

    if (success) {
        p->failures = 0u;
        if (p->successes < 255u) ++p->successes;
        p->cursor = (uint8_t)((p->cursor + 1u) % p->step_count);
        if (p->successes >= MEM_PROC_ACTIVE_AFTER) p->state = MEM_PROC_ACTIVE;
    } else {
        p->successes = 0u;
        if (p->failures < 255u) ++p->failures;
        p->cursor = 0u;
        if (p->failures >= MEM_PROC_DEPRECATE_AFTER)
            p->state = MEM_PROC_DEPRECATED;
    }
    p->last_seq = ++s->seq;
    s->dirty = true;
    return MEM_OK;
}

size_t mem_prune(mem_store_t *s)
{
    size_t i = 0u;
    size_t removed = 0u;

    if (!s) return 0u;
    while (i < s->proc_count && i < MEM_MAX_PROCS) {
        if (s->procs[i].state == MEM_PROC_DEPRECATED) {
            if (i + 1u < s->proc_count) {
                s->procs[i] = s->procs[s->proc_count - 1u];
            }
            memset(&s->procs[s->proc_count - 1u], 0, sizeof s->procs[0]);
            --s->proc_count;
            ++removed;
        } else {
            ++i;
        }
    }
    if (removed > 0u) {
        (void)mem_trie_rebuild(s);
        s->dirty = true;
    }
    return removed;
}
