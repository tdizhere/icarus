#ifndef SKYDIVE_MEMORY_H
#define SKYDIVE_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * TKT-024 - bounded flat-file memory for Icarus.
 *
 * Design rules (SPEC.md):
 *  - Zero heap: one caller-owned fixed-size struct holds every entry.
 *  - Zero database: plain ASCII markdown bullet lines in the memory folder.
 *  - Hard 5 MB per-file cap: oversized files are refused, never truncated.
 *  - Safe parsing: malformed/overlong lines are skipped, never trusted.
 *  - Preferences: bounded key/value recall with LRU eviction.
 *  - Procedures: draft -> active -> deprecated lifecycle plus a bounded trie
 *    (the SkillTrie) for exact procedure lookup.
 *
 * Flat-file grammar (one record per line, '#' starts a comment):
 *
 *   - pref: <key> = <value>
 *   - proc: <name> [draft|active|deprecated] ok=<0-255> fail=<0-255> :: <step> > <step>
 *
 * Keys/names are normalized to lowercase [a-z0-9_.-] and must start
 * alphanumeric. Values and steps are printable ASCII, trimmed, and may not
 * contain control bytes (steps also may not contain the '>' separator).
 * Unknown lines are ignored; the parser never allocates and never overflows.
 *
 * Runtime-only fields (never persisted): preference uses/last_seq and the
 * procedure cursor (a reloaded procedure restarts at step 0). Lifecycle
 * state and success/failure counters are persisted.
 *
 * All strings are NUL-terminated and validated by length before copying.
 */

#define MEM_MAX_FILE_BYTES   (5u * 1024u * 1024u) /* hard per-file cap, 5 MB */
#define MEM_MAX_PREFS        64u
#define MEM_MAX_PROCS        32u
#define MEM_MAX_KEY_CHARS    32u
#define MEM_MAX_VALUE_CHARS  256u
#define MEM_MAX_STEPS        8u
#define MEM_MAX_STEP_CHARS   96u
#define MEM_MAX_LINE_CHARS   1024u
#define MEM_MAX_PATH_CHARS   512u /* keeps room for the ".tmp" save suffix */

#define MEM_TRIE_NODES       768u
#define MEM_TRIE_ALPHABET    39u /* a-z, 0-9, '_', '-', '.' */

#define MEM_PROC_ACTIVE_AFTER      2u /* consecutive successes -> active    */
#define MEM_PROC_DEPRECATE_AFTER   3u /* consecutive failures  -> deprecated */

typedef enum {
    MEM_OK           = 0,
    MEM_ERR_NULL     = 1, /* NULL pointer argument                  */
    MEM_ERR_PATH     = 2, /* unsafe/empty/too-long path             */
    MEM_ERR_IO       = 3, /* fopen/fread/fwrite/rename failure      */
    MEM_ERR_TOO_BIG  = 4, /* file or serialized form exceeds 5 MB   */
    MEM_ERR_FULL     = 5, /* fixed capacity or trie exhausted       */
    MEM_ERR_INVALID  = 6, /* malformed key/value/step/record        */
    MEM_ERR_SPACE    = 7, /* caller output buffer too small         */
    MEM_ERR_STATE    = 8  /* lifecycle state forbids the operation  */
} mem_status_t;

typedef enum {
    MEM_PROC_DRAFT      = 0,
    MEM_PROC_ACTIVE     = 1,
    MEM_PROC_DEPRECATED = 2
} mem_proc_state_t;

typedef struct {
    char     key[MEM_MAX_KEY_CHARS];     /* normalized lowercase */
    char     value[MEM_MAX_VALUE_CHARS]; /* printable ASCII      */
    uint32_t uses;                       /* recall count (runtime only) */
    uint64_t last_seq;                   /* LRU stamp (runtime only)    */
} mem_pref_t;

typedef struct {
    char             name[MEM_MAX_KEY_CHARS];
    char             steps[MEM_MAX_STEPS][MEM_MAX_STEP_CHARS];
    uint8_t          step_count;
    uint8_t          cursor;    /* next step to run, reset on failure */
    uint8_t          successes; /* consecutive success count (capped) */
    uint8_t          failures;  /* consecutive failure count (capped) */
    mem_proc_state_t state;
    uint64_t         last_seq;
} mem_proc_t;

/* Bounded SkillTrie node: child indices, -1 = absent. */
typedef struct {
    int16_t child[MEM_TRIE_ALPHABET];
    int16_t proc; /* procedure index, -1 = no terminal here */
} mem_trie_node_t;

typedef struct {
    char            path[MEM_MAX_PATH_CHARS];
    mem_pref_t      prefs[MEM_MAX_PREFS];
    size_t          pref_count;
    mem_proc_t      procs[MEM_MAX_PROCS];
    size_t          proc_count;
    mem_trie_node_t trie[MEM_TRIE_NODES];
    int16_t         trie_used;
    uint64_t        seq;           /* monotonic LRU stamp source */
    size_t          bytes_on_disk; /* size observed at last load/save */
    unsigned        parse_skips;   /* malformed lines skipped at last load */
    bool            loaded;
    bool            dirty;
} mem_store_t;

_Static_assert(sizeof(mem_store_t) <= 262144u,
               "mem_store_t must stay a small fixed-size struct");

/* Human-readable status token (never NULL). */
const char *mem_status_name(mem_status_t st);

/*
 * Bind a store to a flat-file path. Path must be 1..(MEM_MAX_PATH_CHARS-5)
 * printable ASCII bytes, contain no wildcards and no ".." component.
 * Touches no file; entries start empty.
 */
mem_status_t mem_init(mem_store_t *s, const char *path);

/* Drop every entry but keep the bound path. */
void mem_clear(mem_store_t *s);

/*
 * Load the bound file. A missing file is an empty store (MEM_OK). A file
 * larger than MEM_MAX_FILE_BYTES is refused with MEM_ERR_TOO_BIG and the
 * store is left untouched. Malformed lines are skipped and counted in
 * parse_skips; the load still succeeds.
 */
mem_status_t mem_load(mem_store_t *s);

/* Exact size mem_save() would write, or 0 if serialization cannot fit. */
size_t mem_serialized_size(const mem_store_t *s);

/*
 * Atomically-ish save: write "<path>.tmp" (bounded stdio buffer, hard cap),
 * then replace the destination. Refuses to write anything over the cap.
 */
mem_status_t mem_save(mem_store_t *s);

/* ---------------- preferences ---------------- */

/* Insert or update. Evicts the least-recently-used entry when full. */
mem_status_t mem_set_pref(mem_store_t *s, const char *key, const char *value);

/* Copy the value out and mark the entry most-recently-used. */
bool mem_get_pref(mem_store_t *s, const char *key, char *out, size_t out_chars);

bool mem_has_pref(const mem_store_t *s, const char *key);

bool mem_remove_pref(mem_store_t *s, const char *key);

/* ---------------- procedures ---------------- */

/*
 * Create a procedure in DRAFT state, or reset an existing one to a fresh
 * DRAFT revision with new steps. Steps are trimmed and validated up front;
 * nothing is stored on error. Returns MEM_ERR_FULL when capacity or the
 * trie is exhausted.
 */
mem_status_t mem_learn_proc(mem_store_t *s, const char *name,
                            const char *const *steps, size_t step_count);

/* Read-only lookup through the SkillTrie. *out is NULL on failure. */
mem_status_t mem_get_proc(const mem_store_t *s, const char *name,
                          const mem_proc_t **out);

/* Copy the current step (cursor) into out. Deprecated procedures refuse. */
mem_status_t mem_proc_next_step(mem_store_t *s, const char *name,
                                char *out, size_t out_chars);

/*
 * Record one run: success advances the cursor and promotes DRAFT -> ACTIVE
 * after MEM_PROC_ACTIVE_AFTER successes; failure rewinds the cursor and
 * deprecates after MEM_PROC_DEPRECATE_AFTER failures.
 */
mem_status_t mem_proc_record(mem_store_t *s, const char *name, bool success);

/* Remove every DEPRECATED procedure. Returns how many were dropped. */
size_t mem_prune(mem_store_t *s);

#ifdef __cplusplus
}
#endif

#endif /* SKYDIVE_MEMORY_H */
