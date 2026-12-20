/*
 * test_memory.c - deterministic suite for the bounded flat-file memory
 * module (TKT-024): zero heap, fixed capacity, safe parsing, 5 MB cap,
 * preference LRU and procedure lifecycle.
 *
 * Build: gcc -Wall -Wextra -Werror -std=c11 -O2 -s -Imemory
 *        memory/memory.c tests/memory/test_memory.c -o tests/memory/test_memory.exe
 */
#include <stdio.h>
#include <string.h>

#include "memory.h"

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

/* Fixed-size stores: the module itself never allocates. */
static mem_store_t g_a;
static mem_store_t g_b;
static mem_store_t g_c;

static char g_dir[400] = "tests/memory";
static char P_PARSE[512];
static char P_LONG[512];
static char P_NUL[512];
static char P_CRLF[512];
static char P_ROUND[512];
static char P_CAP[512];
static char P_OVER[512];

static void set_dir(const char *argv0)
{
    const char *slash = NULL;
    const char *p;
    size_t n;

    for (p = argv0; p && *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') slash = p;
    }
    if (!slash) return;
    n = (size_t)(slash - argv0);
    if (n == 0u || n + 1u >= sizeof g_dir) return;
    memcpy(g_dir, argv0, n);
    g_dir[n] = '\0';
}

static void join_path(char *out, size_t cap, const char *name)
{
    (void)snprintf(out, cap, "%s/%s", g_dir, name);
}

static void init_paths(void)
{
    join_path(P_PARSE, sizeof P_PARSE, "tmp_icarus_parse.md");
    join_path(P_LONG, sizeof P_LONG, "tmp_icarus_long.md");
    join_path(P_NUL, sizeof P_NUL, "tmp_icarus_nul.md");
    join_path(P_CRLF, sizeof P_CRLF, "tmp_icarus_crlf.md");
    join_path(P_ROUND, sizeof P_ROUND, "tmp_icarus_round.md");
    join_path(P_CAP, sizeof P_CAP, "tmp_icarus_cap.md");
    join_path(P_OVER, sizeof P_OVER, "tmp_icarus_over.md");
}

static void cleanup_files(void)
{
    (void)remove(P_PARSE);
    (void)remove(P_LONG);
    (void)remove(P_NUL);
    (void)remove(P_CRLF);
    (void)remove(P_ROUND);
    (void)remove(P_CAP);
    (void)remove(P_OVER);
}

static bool write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    size_t n;
    size_t w;

    if (!f) return false;
    n = strlen(text);
    w = fwrite(text, 1u, n, f);
    if (fclose(f) != 0) return false;
    return w == n;
}

static long file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    long size;

    if (!f) return -1;
    if (fseek(f, 0L, SEEK_END) != 0) {
        (void)fclose(f);
        return -1;
    }
    size = ftell(f);
    (void)fclose(f);
    return size;
}

/* Fill with comment lines (ignored by the parser) to an exact byte count. */
static bool write_filler(const char *path, unsigned long long bytes)
{
    char line[80];
    unsigned long long written = 0u;
    FILE *f = fopen(path, "wb");

    if (!f) return false;
    memset(line, 'x', sizeof line);
    line[0] = '#';
    line[1] = ' ';
    line[78] = '\n';
    line[79] = '\0';
    while (written + 79u <= bytes) {
        if (fwrite(line, 1u, 79u, f) != 79u) {
            (void)fclose(f);
            return false;
        }
        written += 79u;
    }
    while (written < bytes) {
        if (fputc('\n', f) == EOF) {
            (void)fclose(f);
            return false;
        }
        ++written;
    }
    return fclose(f) == 0;
}

/* ------------------------------------------------------------------------- */
/* 1. Init, path validation, fixed-size guarantees                           */
/* ------------------------------------------------------------------------- */
static void test_01_init(void)
{
    mem_store_t s;
    char long_path[520];
    char key[MEM_MAX_KEY_CHARS + 8];

    printf("\n== Group 1: init + path validation ==\n");
    check(mem_init(NULL, P_PARSE) == MEM_ERR_NULL,
          "1.1 init(NULL store) -> null");
    check(mem_init(&s, NULL) == MEM_ERR_NULL,
          "1.2 init(NULL path) -> null");
    check(mem_init(&s, "") == MEM_ERR_PATH,
          "1.3 empty path rejected");
    check(mem_init(&s, "a/../b.md") == MEM_ERR_PATH,
          "1.4 '..' component rejected");
    check(mem_init(&s, "..") == MEM_ERR_PATH,
          "1.5 bare '..' rejected");
    check(mem_init(&s, "bad*name.md") == MEM_ERR_PATH,
          "1.6 wildcard '*' rejected");
    check(mem_init(&s, "bad?name.md") == MEM_ERR_PATH,
          "1.7 wildcard '?' rejected");
    check(mem_init(&s, "tab\tname.md") == MEM_ERR_PATH,
          "1.8 control byte in path rejected");

    memset(long_path, 'a', sizeof long_path - 1u);
    long_path[507] = '\0';
    check(mem_init(&s, long_path) == MEM_ERR_PATH,
          "1.9 path without room for .tmp rejected");

    check(mem_init(&s, P_PARSE) == MEM_OK,
          "1.10 valid path accepted");
    check(s.pref_count == 0u && s.proc_count == 0u,
          "1.11 init starts with zero entries");
    check(!s.loaded && !s.dirty,
          "1.12 init is not loaded and not dirty");
    check(strcmp(s.path, P_PARSE) == 0,
          "1.13 path stored verbatim");
    check(s.trie_used == 1,
          "1.14 trie starts with only the root node");

    mem_clear(NULL);
    check(true, "1.15 mem_clear(NULL) does not crash");

    /* Key length boundary is enforced, not truncated. */
    memset(key, 'k', sizeof key - 1u);
    key[sizeof key - 1u] = '\0';
    check(mem_set_pref(&s, key, "v") == MEM_ERR_INVALID,
          "1.16 overlong key rejected, never truncated");
}

/* ------------------------------------------------------------------------- */
/* 2. Preference lifecycle                                                   */
/* ------------------------------------------------------------------------- */
static void test_02_prefs(void)
{
    mem_store_t s;
    char buf[64];
    char small[4];
    char ctrl_value[8];
    char long_key[MEM_MAX_KEY_CHARS + 8];

    printf("\n== Group 2: preference lifecycle ==\n");
    check(mem_init(&s, P_PARSE) == MEM_OK, "2.0 store bound");

    check(mem_set_pref(&s, "style", "concise") == MEM_OK,
          "2.1 set preference");
    check(mem_get_pref(&s, "style", buf, sizeof buf) &&
          strcmp(buf, "concise") == 0,
          "2.2 get preference");
    check(mem_get_pref(&s, "STYLE", buf, sizeof buf) &&
          strcmp(buf, "concise") == 0,
          "2.3 key lookup is case-insensitive");
    check(s.prefs[0].uses == 2u,
          "2.4 successful gets bump the use counter");
    check(mem_has_pref(&s, "Style"), "2.5 has_pref is case-insensitive");
    check(!mem_has_pref(&s, "missing"), "2.6 missing preference absent");

    check(mem_set_pref(&s, "style", "evidence first") == MEM_OK &&
          s.pref_count == 1u,
          "2.7 update replaces in place");
    check(mem_get_pref(&s, "style", buf, sizeof buf) &&
          strcmp(buf, "evidence first") == 0,
          "2.8 update stored new value");

    check(mem_set_pref(&s, "trimmed", "  concise mode  ") == MEM_OK,
          "2.9 surrounding spaces accepted");
    check(mem_get_pref(&s, "trimmed", buf, sizeof buf) &&
          strcmp(buf, "concise mode") == 0,
          "2.10 value trimmed on write");

    check(mem_set_pref(&s, "empty", "") == MEM_ERR_INVALID,
          "2.11 empty value rejected");
    check(mem_set_pref(&s, "", "x") == MEM_ERR_INVALID,
          "2.12 empty key rejected");
    check(mem_set_pref(&s, "bad key", "x") == MEM_ERR_INVALID,
          "2.13 space in key rejected");
    check(mem_set_pref(&s, "_lead", "x") == MEM_ERR_INVALID,
          "2.14 leading underscore rejected");
    check(mem_set_pref(&s, "k!", "x") == MEM_ERR_INVALID,
          "2.15 punctuation in key rejected");

    memset(long_key, 'k', sizeof long_key - 1u);
    long_key[sizeof long_key - 1u] = '\0';
    check(mem_set_pref(&s, long_key, "x") == MEM_ERR_INVALID,
          "2.16 overlong key rejected");

    ctrl_value[0] = 'a';
    ctrl_value[1] = '\t';
    ctrl_value[2] = 'b';
    ctrl_value[3] = '\0';
    check(mem_set_pref(&s, "ctrl", ctrl_value) == MEM_ERR_INVALID,
          "2.17 control byte in value rejected");

    check(mem_set_pref(NULL, "k", "v") == MEM_ERR_NULL,
          "2.18 set(NULL store) -> null");
    check(!mem_get_pref(&s, "missing", buf, sizeof buf),
          "2.19 get missing -> false");

    small[0] = 'X';
    small[1] = '\0';
    check(!mem_get_pref(&s, "style", small, sizeof small) &&
          small[0] == 'X',
          "2.20 short output buffer fails without partial copy");
    check(!mem_get_pref(&s, "style", NULL, 64u),
          "2.21 NULL output buffer -> false");

    check(mem_remove_pref(&s, "STYLE") && !mem_has_pref(&s, "style"),
          "2.22 remove is case-insensitive");
    check(!mem_remove_pref(&s, "style"),
          "2.23 removing a missing key -> false");
    check(s.pref_count == 1u,
          "2.24 remove keeps the remaining entry");
}

/* ------------------------------------------------------------------------- */
/* 3. Preference capacity + LRU eviction                                     */
/* ------------------------------------------------------------------------- */
static void test_03_pref_capacity(void)
{
    mem_store_t s;
    char key[16];
    char buf[16];
    bool all_ok = true;
    int i;

    printf("\n== Group 3: preference capacity + LRU ==\n");
    check(mem_init(&s, P_PARSE) == MEM_OK, "3.0 store bound");

    for (i = 0; i < (int)MEM_MAX_PREFS; ++i) {
        (void)snprintf(key, sizeof key, "k%02d", i);
        if (mem_set_pref(&s, key, "v") != MEM_OK) all_ok = false;
    }
    check(all_ok, "3.1 fill within capacity");
    check(s.pref_count == MEM_MAX_PREFS,
          "3.2 capacity reached at fixed maximum");

    check(mem_set_pref(&s, "k64", "v") == MEM_OK &&
          s.pref_count == MEM_MAX_PREFS,
          "3.3 insert when full stays bounded");
    check(mem_has_pref(&s, "k64"), "3.4 newest preference retained");
    check(!mem_has_pref(&s, "k00"),
          "3.5 least-recently-used entry evicted");

    check(mem_get_pref(&s, "k01", buf, sizeof buf),
          "3.6 touch a preference before eviction");
    check(mem_set_pref(&s, "k65", "v") == MEM_OK,
          "3.7 insert again when full");
    check(mem_has_pref(&s, "k01"),
          "3.8 recently used entry survives");
    check(!mem_has_pref(&s, "k02"),
          "3.9 next least-recently-used evicted");
    check(mem_set_pref(&s, "k03", "updated") == MEM_OK &&
          s.pref_count == MEM_MAX_PREFS && mem_has_pref(&s, "k04"),
          "3.10 updating when full evicts nothing");
}

/* ------------------------------------------------------------------------- */
/* 4. Procedure lifecycle                                                    */
/* ------------------------------------------------------------------------- */
static void test_04_proc_lifecycle(void)
{
    const char *const steps3[] = { "launch app", "type query", "press enter" };
    const char *const steps2[] = { "open", "click" };
    const char *const bad_step[] = { "a > b" };
    const char *const ctrl_step[] = { "tab\there" };
    const char *const empty_step[] = { "   " };
    const char *const too_many[] = {
        "1", "2", "3", "4", "5", "6", "7", "8", "9"
    };
    const char *const null_step[] = { NULL };
    char big_step[MEM_MAX_STEP_CHARS + 8];
    char step[64];
    const mem_proc_t *p = NULL;

    printf("\n== Group 4: procedure lifecycle ==\n");
    check(mem_init(&g_a, P_PARSE) == MEM_OK, "4.0 store bound");

    check(mem_learn_proc(&g_a, "Open_Browser", steps3, 3u) == MEM_OK,
          "4.1 learn procedure (name normalized)");
    check(mem_get_proc(&g_a, "open_browser", &p) == MEM_OK && p != NULL,
          "4.2 procedure lookup succeeds");
    check(p->state == MEM_PROC_DRAFT, "4.3 new procedure starts DRAFT");
    check(p->step_count == 3u && p->cursor == 0u,
          "4.4 steps stored, cursor at first step");

    check(mem_proc_next_step(&g_a, "open_browser", step, sizeof step) ==
          MEM_OK && strcmp(step, "launch app") == 0,
          "4.5 next step is the first step");

    check(mem_proc_record(&g_a, "open_browser", true) == MEM_OK &&
          p->cursor == 1u && p->successes == 1u &&
          p->state == MEM_PROC_DRAFT,
          "4.6 first success advances cursor, stays DRAFT");
    check(mem_proc_next_step(&g_a, "open_browser", step, sizeof step) ==
          MEM_OK && strcmp(step, "type query") == 0,
          "4.7 cursor advanced to second step");

    check(mem_proc_record(&g_a, "open_browser", true) == MEM_OK &&
          p->successes == 2u && p->state == MEM_PROC_ACTIVE,
          "4.8 second success promotes to ACTIVE");
    check(mem_proc_record(&g_a, "open_browser", true) == MEM_OK &&
          p->cursor == 0u,
          "4.9 cursor wraps after the last step");

    check(mem_proc_record(&g_a, "open_browser", false) == MEM_OK &&
          p->failures == 1u && p->cursor == 0u &&
          p->state == MEM_PROC_ACTIVE,
          "4.10 failure rewinds cursor, stays ACTIVE");
    check(mem_proc_record(&g_a, "open_browser", false) == MEM_OK &&
          p->failures == 2u,
          "4.11 second failure counted");
    check(mem_proc_record(&g_a, "open_browser", false) == MEM_OK &&
          p->failures == 3u && p->state == MEM_PROC_DEPRECATED,
          "4.12 third failure deprecates the procedure");
    check(mem_proc_record(&g_a, "open_browser", true) == MEM_ERR_STATE,
          "4.13 deprecated procedure refuses success");
    check(mem_proc_next_step(&g_a, "open_browser", step, sizeof step) ==
          MEM_ERR_STATE,
          "4.14 deprecated procedure refuses next step");

    check(mem_learn_proc(&g_a, "open_browser", steps2, 2u) == MEM_OK &&
          p->state == MEM_PROC_DRAFT && p->successes == 0u &&
          p->failures == 0u && p->step_count == 2u,
          "4.15 re-learning resets lifecycle to a DRAFT revision");
    check(g_a.proc_count == 1u,
          "4.16 re-learning does not duplicate the entry");

    check(mem_learn_proc(&g_a, NULL, steps2, 2u) == MEM_ERR_NULL,
          "4.17 NULL name rejected");
    check(mem_learn_proc(&g_a, "", steps2, 2u) == MEM_ERR_INVALID,
          "4.18 empty name rejected");
    check(mem_learn_proc(&g_a, "bad name", steps2, 2u) == MEM_ERR_INVALID,
          "4.19 space in name rejected");
    check(mem_learn_proc(&g_a, "no_steps", steps2, 0u) == MEM_ERR_INVALID,
          "4.20 zero steps rejected");
    check(mem_learn_proc(&g_a, "too_many", too_many, 9u) == MEM_ERR_INVALID,
          "4.21 more than MEM_MAX_STEPS rejected");
    check(mem_learn_proc(&g_a, "null_step", null_step, 1u) == MEM_ERR_NULL,
          "4.22 NULL step rejected");
    check(mem_learn_proc(&g_a, "arrow", bad_step, 1u) == MEM_ERR_INVALID,
          "4.23 '>' inside a step rejected");
    check(mem_learn_proc(&g_a, "ctrl", ctrl_step, 1u) == MEM_ERR_INVALID,
          "4.24 control byte inside a step rejected");
    check(mem_learn_proc(&g_a, "empty_step", empty_step, 1u) ==
          MEM_ERR_INVALID,
          "4.25 whitespace-only step rejected");

    memset(big_step, 's', sizeof big_step - 1u);
    big_step[sizeof big_step - 1u] = '\0';
    {
        const char *const big[] = { big_step };
        check(mem_learn_proc(&g_a, "big", big, 1u) == MEM_ERR_INVALID,
              "4.26 overlong step rejected");
    }

    p = NULL;
    check(mem_get_proc(&g_a, "missing", &p) == MEM_ERR_INVALID && p == NULL,
          "4.27 unknown procedure -> invalid, out NULL");
    check(mem_get_proc(&g_a, "open_browser", NULL) == MEM_ERR_NULL,
          "4.28 NULL out pointer rejected");
    check(mem_proc_record(&g_a, "missing", true) == MEM_ERR_INVALID,
          "4.29 recording an unknown procedure fails closed");
    check(mem_proc_next_step(&g_a, "open_browser", step, 2u) ==
          MEM_ERR_SPACE,
          "4.30 short step buffer -> space error");
}

/* ------------------------------------------------------------------------- */
/* 5. Procedure capacity + bounded SkillTrie                                 */
/* ------------------------------------------------------------------------- */
static void test_05_proc_capacity(void)
{
    const char *const one[] = { "do it" };
    const char *const two[] = { "do it", "then it" };
    const mem_proc_t *p = NULL;
    char name[40];
    int i;
    bool saw_full = false;
    bool all_found = true;
    bool all_ok = true;

    printf("\n== Group 5: procedure capacity + SkillTrie ==\n");
    check(mem_init(&g_a, P_PARSE) == MEM_OK, "5.0 store bound");

    for (i = 0; i < (int)MEM_MAX_PROCS; ++i) {
        (void)snprintf(name, sizeof name, "proc_%02d", i);
        if (mem_learn_proc(&g_a, name, one, 1u) != MEM_OK) all_ok = false;
    }
    check(all_ok, "5.1 fill procedure capacity");
    check(g_a.proc_count == MEM_MAX_PROCS,
          "5.2 procedure capacity reached");
    check(mem_learn_proc(&g_a, "proc_32", one, 1u) == MEM_ERR_FULL,
          "5.3 insert when full -> full");

    for (i = 0; i < (int)g_a.proc_count; ++i) {
        if (mem_get_proc(&g_a, g_a.procs[i].name, &p) != MEM_OK) {
            all_found = false;
        }
    }
    check(all_found, "5.4 every stored procedure resolves through the trie");
    check(mem_get_proc(&g_a, "PROC_05", &p) == MEM_OK,
          "5.5 trie lookup is case-insensitive");
    check(mem_get_proc(&g_a, "proc_5", &p) == MEM_ERR_INVALID,
          "5.6 trie lookup requires an exact name");
    check(mem_get_proc(&g_a, "proc_0", &p) == MEM_ERR_INVALID,
          "5.7 prefix does not match a stored procedure");

    check(mem_learn_proc(&g_a, "proc_00", two, 2u) == MEM_OK &&
          g_a.proc_count == MEM_MAX_PROCS,
          "5.8 revising at capacity keeps the count fixed");

    /* Long distinct names exhaust the trie before the entry array. */
    check(mem_init(&g_a, P_PARSE) == MEM_OK, "5.9 fresh store for trie cap");
    for (i = 0; i < (int)MEM_MAX_PROCS; ++i) {
        (void)snprintf(name, sizeof name, "n%02d_%025d", i, i);
        if (mem_learn_proc(&g_a, name, one, 1u) != MEM_OK) {
            saw_full = true;
            break;
        }
    }
    check(saw_full, "5.10 trie exhaustion fails closed with full");
    check(g_a.proc_count < MEM_MAX_PROCS,
          "5.11 trie exhaustion never overruns the store");

    all_found = true;
    for (i = 0; i < (int)g_a.proc_count; ++i) {
        if (mem_get_proc(&g_a, g_a.procs[i].name, &p) != MEM_OK) {
            all_found = false;
        }
    }
    check(all_found, "5.12 trie stays consistent after a failed insert");
}

/* ------------------------------------------------------------------------- */
/* 6. Safe parsing of hostile/malformed flat files                           */
/* ------------------------------------------------------------------------- */
static void test_06_parse(void)
{
    static const char *const MALFORMED =
        "# comment line\n"
        "\n"
        "- pref: Style = concise\n"
        "- pref: style = evidence first\n"
        "- pref: bad key! = x\n"
        "- pref: noequals\n"
        "- pref: = emptykey\n"
        "- pref: empty_value = \n"
        "- pref: truncated = ok\n"
        "- pref: tabbed = a\tb\n"
        "- proc: open_app [active] ok=2 fail=0 :: launch > focus\n"
        "- proc: bad_state [nonsense] ok=0 fail=0 :: x\n"
        "- proc: nosteps [draft] ok=0 fail=0 ::\n"
        "- proc: nocolons\n"
        "- proc: overflow [draft] ok=999 fail=999 :: a > b\n"
        "- proc: dupstep [draft] ok=0 fail=0 :: a >> b\n"
        "- unknown directive\n"
        "- pref: after = parsed\n";
    const mem_proc_t *p = NULL;
    char buf[64];
    char big[2100];
    size_t n = 0u;
    FILE *f;

    printf("\n== Group 6: safe parsing ==\n");
    check(write_text(P_PARSE, MALFORMED), "6.0 malformed fixture written");
    check(mem_init(&g_a, P_PARSE) == MEM_OK, "6.1 store bound");
    check(mem_load(&g_a) == MEM_OK, "6.2 load succeeds despite bad lines");
    check(g_a.parse_skips == 11u,
          "6.3 exactly the malformed lines are skipped");
    check(g_a.pref_count == 3u, "6.4 only valid preferences survive");
    check(g_a.proc_count == 1u, "6.5 only the valid procedure survives");

    check(mem_get_pref(&g_a, "STYLE", buf, sizeof buf) &&
          strcmp(buf, "evidence first") == 0,
          "6.6 duplicate keys: last valid line wins");
    check(mem_has_pref(&g_a, "truncated") && mem_has_pref(&g_a, "after"),
          "6.7 valid lines after bad ones still parse");
    check(!mem_has_pref(&g_a, "noequals") &&
          !mem_has_pref(&g_a, "empty_value") &&
          !mem_has_pref(&g_a, "tabbed"),
          "6.8 malformed preferences were not stored");

    check(mem_get_proc(&g_a, "open_app", &p) == MEM_OK &&
          p->state == MEM_PROC_ACTIVE && p->successes == 2u &&
          p->step_count == 2u,
          "6.9 valid procedure metadata parsed");
    check(mem_proc_next_step(&g_a, "open_app", buf, sizeof buf) == MEM_OK &&
          strcmp(buf, "launch") == 0,
          "6.10 parsed procedure steps are intact");
    check(mem_get_proc(&g_a, "bad_state", &p) == MEM_ERR_INVALID &&
          mem_get_proc(&g_a, "nosteps", &p) == MEM_ERR_INVALID &&
          mem_get_proc(&g_a, "overflow", &p) == MEM_ERR_INVALID &&
          mem_get_proc(&g_a, "dupstep", &p) == MEM_ERR_INVALID,
          "6.11 malformed procedures were not stored");

    /* A line longer than the fixed line buffer is skipped, not truncated. */
    n += (size_t)snprintf(big + n, sizeof big - n, "- pref: longkey = ");
    memset(big + n, 'x', 1500u);
    n += 1500u;
    (void)snprintf(big + n, sizeof big - n, "\n- pref: short = yes\n");
    check(write_text(P_LONG, big), "6.12 overlong fixture written");
    check(mem_init(&g_b, P_LONG) == MEM_OK && mem_load(&g_b) == MEM_OK,
          "6.13 overlong file loads");
    check(g_b.parse_skips == 1u && !mem_has_pref(&g_b, "longkey") &&
          mem_has_pref(&g_b, "short"),
          "6.14 overlong line skipped, next line parsed");

    /* Embedded NUL bytes invalidate only their own line. */
    f = fopen(P_NUL, "wb");
    check(f != NULL, "6.15 NUL fixture opened");
    if (f) {
        (void)fputs("- pref: nul = a", f);
        (void)fputc('\0', f);
        (void)fputs("b\n- pref: clean = yes\n", f);
        (void)fclose(f);
    }
    check(mem_init(&g_b, P_NUL) == MEM_OK && mem_load(&g_b) == MEM_OK,
          "6.16 file with embedded NUL loads");
    check(g_b.parse_skips == 1u && !mem_has_pref(&g_b, "nul") &&
          mem_has_pref(&g_b, "clean"),
          "6.17 NUL line skipped, following line parsed");

    /* CRLF line endings are tolerated. */
    check(write_text(P_CRLF, "- pref: crlf = works\r\n"),
          "6.18 CRLF fixture written");
    check(mem_init(&g_b, P_CRLF) == MEM_OK && mem_load(&g_b) == MEM_OK &&
          mem_get_pref(&g_b, "crlf", buf, sizeof buf) &&
          strcmp(buf, "works") == 0,
          "6.19 CRLF line parsed");

    /* A store that failed to parse never keeps half a record. */
    check(g_a.pref_count == 3u && g_a.proc_count == 1u,
          "6.20 skipped lines leave no partial entries");
}

/* ------------------------------------------------------------------------- */
/* 7. Save/load round trip                                                   */
/* ------------------------------------------------------------------------- */
static void test_07_roundtrip(void)
{
    const char *const steps3[] = { "launch", "type", "enter" };
    const char *const one[] = { "single" };
    const mem_proc_t *p = NULL;
    char buf[64];
    size_t size;
    long disk;

    printf("\n== Group 7: save/load round trip ==\n");
    check(mem_init(&g_a, P_ROUND) == MEM_OK, "7.0 store bound");

    check(mem_set_pref(&g_a, "style", "concise") == MEM_OK &&
          mem_set_pref(&g_a, "voice", "push to talk") == MEM_OK,
          "7.1 preferences prepared");
    check(mem_learn_proc(&g_a, "open_app", steps3, 3u) == MEM_OK &&
          mem_proc_record(&g_a, "open_app", true) == MEM_OK &&
          mem_proc_record(&g_a, "open_app", true) == MEM_OK,
          "7.2 active procedure prepared");
    check(mem_learn_proc(&g_a, "draft_proc", one, 1u) == MEM_OK,
          "7.3 draft procedure prepared");
    check(mem_learn_proc(&g_a, "dead_proc", one, 1u) == MEM_OK &&
          mem_proc_record(&g_a, "dead_proc", false) == MEM_OK &&
          mem_proc_record(&g_a, "dead_proc", false) == MEM_OK &&
          mem_proc_record(&g_a, "dead_proc", false) == MEM_OK,
          "7.4 deprecated procedure prepared");

    size = mem_serialized_size(&g_a);
    check(size > 0u && size <= MEM_MAX_FILE_BYTES,
          "7.5 serialized size is bounded");
    check(mem_save(&g_a) == MEM_OK, "7.6 save succeeds");
    disk = file_size(P_ROUND);
    check(disk >= 0 && (size_t)disk == size,
          "7.7 on-disk size equals the reported size");
    check(!g_a.dirty, "7.8 save clears the dirty flag");

    check(mem_init(&g_b, P_ROUND) == MEM_OK, "7.9 second store bound");
    check(mem_load(&g_b) == MEM_OK, "7.10 reload succeeds");
    check(g_b.parse_skips == 0u, "7.11 saved file parses without skips");
    check(g_b.pref_count == 2u && g_b.proc_count == 3u,
          "7.12 all entries round-tripped");

    check(mem_get_pref(&g_b, "style", buf, sizeof buf) &&
          strcmp(buf, "concise") == 0,
          "7.13 preference value round-tripped");
    check(mem_get_proc(&g_b, "open_app", &p) == MEM_OK &&
          p->state == MEM_PROC_ACTIVE && p->successes == 2u &&
          p->step_count == 3u && p->cursor == 0u,
          "7.14 active procedure lifecycle round-tripped");
    check(mem_get_proc(&g_b, "dead_proc", &p) == MEM_OK &&
          p->state == MEM_PROC_DEPRECATED && p->failures == 3u,
          "7.15 deprecated procedure lifecycle round-tripped");

    check(mem_serialized_size(&g_b) == size,
          "7.16 reload then serialize is byte-stable");
    check(mem_save(&g_b) == MEM_OK, "7.17 re-save succeeds");

    check(mem_prune(&g_b) == 1u && g_b.proc_count == 2u,
          "7.18 prune drops the deprecated procedure");
    check(mem_get_proc(&g_b, "dead_proc", &p) == MEM_ERR_INVALID,
          "7.19 pruned procedure is gone from the trie");
    check(mem_save(&g_b) == MEM_OK, "7.20 save after prune");
    check(mem_load(&g_a) == MEM_OK && g_a.proc_count == 2u,
          "7.21 pruned state persists across reload");
}

/* ------------------------------------------------------------------------- */
/* 8. 5 MB hard cap + IO failure paths                                       */
/* ------------------------------------------------------------------------- */
static void test_08_cap(void)
{
    char missing[600];
    char too_long[600];
    size_t size;

    printf("\n== Group 8: 5 MB cap + IO safety ==\n");
    check(write_filler(P_OVER, (unsigned long long)MEM_MAX_FILE_BYTES + 1u),
          "8.0 oversized fixture written");
    check(mem_init(&g_c, P_OVER) == MEM_OK &&
          mem_set_pref(&g_c, "keep", "yes") == MEM_OK,
          "8.1 store prepared with one preference");
    check(mem_load(&g_c) == MEM_ERR_TOO_BIG,
          "8.2 file one byte over the cap is refused");
    check(mem_has_pref(&g_c, "keep") && !g_c.loaded,
          "8.3 refused load leaves the store untouched");

    check(write_filler(P_CAP, (unsigned long long)MEM_MAX_FILE_BYTES),
          "8.4 exact-cap fixture written");
    check(mem_init(&g_c, P_CAP) == MEM_OK && mem_load(&g_c) == MEM_OK,
          "8.5 file exactly at the cap is accepted");
    check(g_c.parse_skips == 0u && g_c.pref_count == 0u &&
          g_c.bytes_on_disk == MEM_MAX_FILE_BYTES,
          "8.6 exact-cap file fully consumed, no entries invented");

    size = mem_serialized_size(&g_a);
    check(size > 0u && size <= MEM_MAX_FILE_BYTES,
          "8.7 serialization always respects the cap");

    join_path(missing, sizeof missing, "no_such_dir/mem.md");
    check(mem_init(&g_c, missing) == MEM_OK, "8.8 path with new dir accepted");
    check(mem_set_pref(&g_c, "k", "v") == MEM_OK &&
          mem_save(&g_c) == MEM_ERR_IO,
          "8.9 unwritable destination fails closed");
    check(mem_has_pref(&g_c, "k"),
          "8.10 failed save keeps in-memory data");

    join_path(missing, sizeof missing, "does_not_exist_xyz.md");
    check(mem_init(&g_c, missing) == MEM_OK, "8.11 missing file path bound");
    check(mem_load(&g_c) == MEM_OK && g_c.loaded &&
          g_c.pref_count == 0u,
          "8.12 missing file loads as an empty store");

    memset(too_long, 'a', sizeof too_long - 1u);
    too_long[sizeof too_long - 1u] = '\0';
    check(mem_init(&g_c, too_long) == MEM_ERR_PATH,
          "8.13 path beyond the fixed maximum rejected");
}

/* ------------------------------------------------------------------------- */
/* 9. Prune + clear                                                          */
/* ------------------------------------------------------------------------- */
static void test_09_prune_clear(void)
{
    const char *const one[] = { "step" };
    const mem_proc_t *p = NULL;

    printf("\n== Group 9: prune + clear ==\n");
    check(mem_init(&g_b, P_PARSE) == MEM_OK, "9.0 store bound");
    check(mem_learn_proc(&g_b, "keep_a", one, 1u) == MEM_OK &&
          mem_learn_proc(&g_b, "keep_b", one, 1u) == MEM_OK &&
          mem_learn_proc(&g_b, "drop_me", one, 1u) == MEM_OK,
          "9.1 three procedures prepared");
    check(mem_proc_record(&g_b, "drop_me", false) == MEM_OK &&
          mem_proc_record(&g_b, "drop_me", false) == MEM_OK &&
          mem_proc_record(&g_b, "drop_me", false) == MEM_OK,
          "9.2 one procedure deprecated");
    check(mem_prune(&g_b) == 1u && g_b.proc_count == 2u,
          "9.3 prune removes only deprecated entries");
    check(mem_get_proc(&g_b, "drop_me", &p) == MEM_ERR_INVALID,
          "9.4 deprecated entry removed");
    check(mem_get_proc(&g_b, "keep_a", &p) == MEM_OK &&
          mem_get_proc(&g_b, "keep_b", &p) == MEM_OK,
          "9.5 trie rebuilt for surviving procedures");
    check(mem_prune(&g_b) == 0u, "9.6 second prune removes nothing");

    check(mem_set_pref(&g_b, "k", "v") == MEM_OK, "9.7 preference set");
    mem_clear(&g_b);
    check(g_b.pref_count == 0u && g_b.proc_count == 0u && !g_b.loaded,
          "9.8 clear empties entries and marks unloaded");
    check(strcmp(g_b.path, P_PARSE) == 0,
          "9.9 clear keeps the bound path");
    check(mem_prune(NULL) == 0u, "9.10 prune(NULL) -> 0");
}

/* ------------------------------------------------------------------------- */
/* 10. Status tokens                                                         */
/* ------------------------------------------------------------------------- */
static void test_10_status(void)
{
    printf("\n== Group 10: status tokens ==\n");
    check(strcmp(mem_status_name(MEM_OK), "ok") == 0,
          "10.1 MEM_OK token");
    check(strcmp(mem_status_name(MEM_ERR_TOO_BIG), "too_big") == 0,
          "10.2 MEM_ERR_TOO_BIG token");
    check(strcmp(mem_status_name(MEM_ERR_STATE), "state") == 0,
          "10.3 MEM_ERR_STATE token");
    check(strcmp(mem_status_name((mem_status_t)99), "unknown") == 0,
          "10.4 unknown status token");
}

int main(int argc, char **argv)
{
    (void)argc;
    set_dir(argv[0]);
    init_paths();
    cleanup_files();

    printf("=== TKT-024 flat-file memory test suite ===\n");
    printf("NOTE: mem_store_t = %u bytes, zero heap, zero DB, 5 MB cap\n",
           (unsigned)sizeof(mem_store_t));

    check(sizeof(mem_store_t) <= 262144u,
          "0.1 store stays a small fixed-size struct");
    check(MEM_MAX_FILE_BYTES == 5242880u,
          "0.2 5 MB hard cap constant is exact");

    test_01_init();
    test_02_prefs();
    test_03_pref_capacity();
    test_04_proc_lifecycle();
    test_05_proc_capacity();
    test_06_parse();
    test_07_roundtrip();
    test_08_cap();
    test_09_prune_clear();
    test_10_status();

    cleanup_files();

    printf("\n=== SUMMARY: %d/%d [PASS], %d [FAIL] ===\n",
           g_pass, g_pass + g_fail, g_fail);
    return g_fail == 0 ? 0 : 1;
}
