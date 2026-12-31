/*
 * testing/corpus/provenance.c — run provenance
 * (c23-compiler-testing-architecture.md section 14).
 *
 * Every run records its provenance: repository commit, host
 * description, compiler versions, and the harness version. This file
 * builds the run.json object text and supplies the best effort
 * gatherers behind two of its fields:
 *
 *   const char *ct_provenance_repo_commit(const char *repo_root,
 *                                         void *arena);
 *   const char *ct_provenance_host_description(void *arena);
 *   const char *ct_provenance_run_json(const char *repo_commit,
 *                                      const char *host_description,
 *                                      const char *compiler_versions,
 *                                      void *arena);
 *
 * Repository commit, BEST EFFORT, read directly from the git
 * directory (no external dependency, no shell out):
 *   - <root>/.git/HEAD is read; a "ref: <refpath>" line points at
 *     <root>/.git/<refpath>, which is read and trimmed;
 *   - a detached HEAD line already carries the hash.
 * Documented limitation: when the ref file is absent (the ref lives
 * in .git/packed-refs after a clone with few refs), when the
 * repository uses a linked worktree, or when HEAD is unreadable, the
 * function returns NULL and run.json records the field as null. Git
 * plumbing beyond the two-file best effort is out of scope for wave 4.
 *
 * Host description: the frozen platform.h exposes no host identity
 * (uname) service, so the description is gathered best effort from
 * the process environment (HOSTTYPE, then OSTYPE) through
 * platform_getenv and may be NULL; result_store records null when
 * unknown. This contract gap is recorded here and for the
 * integrator.
 *
 * run.json object text (single line plus '\n'). The frozen contract
 * names the fields ("repository commit, host description, compiler
 * versions; all may be NULL when unknown and are recorded as null")
 * but not the JSON keys; the key spellings chosen here are
 * repository_commit / host_description / compiler_versions /
 * harness_version, with the harness version constant:
 *
 *   "ctest 1.0 (wave 4)"
 *
 * All strings escape through ct_json_escape (testing/storage/jsonl.c,
 * the centralized escaper). The text is arena owned by the caller.
 *
 * No heap, no stdio, no OS headers; reads go through
 * platform_read_file and buffers are released through
 * platform_internal_read_release (prototype declared locally, see
 * the note in testing/corpus/manifest.c).
 */

#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"

#include <stddef.h>
#include <stdint.h>

/* See the file header: the documented release channel for
 * platform_read_file buffers. */
void platform_internal_read_release(char *data);

/* Centralized escaper (testing/storage/jsonl.c; declared locally
 * because the frozen headers own the public surface). */
bool ct_json_escape(SC_Buffer *buffer, const char *text);

const char *ct_provenance_repo_commit(const char *repo_root, void *arena);
const char *ct_provenance_host_description(void *arena);
const char *ct_provenance_run_json(const char *repo_commit,
                                   const char *host_description,
                                   const char *compiler_versions,
                                   void *arena);

#define CT_PROVENANCE_PATH_WINDOW ((size_t)4096u)
#define CT_PROVENANCE_REF_WINDOW ((size_t)1024u)
#define CT_PROVENANCE_HASH_MIN ((size_t)40u)
#define CT_PROVENANCE_HASH_MAX ((size_t)64u)

static const char ct_harness_version[] = "ctest 1.0 (wave 4)";

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t provenance_cstr_len(const char *s)
{
    size_t len = 0u;

    if (s == NULL) {
        return 0u;
    }
    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static char *provenance_arena_strdup(SC_Arena *arena, const char *text,
                                     size_t len)
{
    char *copy = (char *)sc_arena_alloc(arena, len + 1u, (size_t)1u);
    size_t i;

    if (copy == NULL) {
        return NULL;
    }
    for (i = 0u; i < len; ++i) {
        copy[i] = text[i];
    }
    copy[len] = '\0';
    return copy;
}

/*
 * Joins dir and name into an exact-size arena buffer via
 * platform_path_join (cannot truncate by construction; see
 * testing/corpus/manifest.c for the same pattern).
 */
static char *provenance_arena_join(SC_Arena *arena, const char *dir,
                                   const char *name)
{
    size_t capacity = provenance_cstr_len(dir) +
                      provenance_cstr_len(name) + 2u;
    char *joined = (char *)sc_arena_alloc(arena, capacity, (size_t)1u);
    size_t needed;

    if (joined == NULL) {
        return NULL;
    }
    needed = platform_path_join(dir, name, joined, capacity);
    if (needed == (size_t)-1 || needed > capacity) {
        return NULL;
    }
    return joined;
}

/* Trims trailing blanks (space, tab, \r, \n) off a span. */
static size_t provenance_trim_end(const char *text, size_t len)
{
    while (len != 0u) {
        char c = text[len - 1u];

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            --len;
        } else {
            break;
        }
    }
    return len;
}

static bool provenance_is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

/* A commit id: 40..64 hex characters (sha1 and sha256 object ids). */
static bool provenance_is_commit(const char *text, size_t len)
{
    size_t i;

    if (len < CT_PROVENANCE_HASH_MIN || len > CT_PROVENANCE_HASH_MAX) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        if (!provenance_is_hex(text[i])) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Repository commit (best effort)                                     */
/* ------------------------------------------------------------------ */

const char *ct_provenance_repo_commit(const char *repo_root, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char dir_window[CT_PROVENANCE_PATH_WINDOW];
    char path_window[CT_PROVENANCE_PATH_WINDOW];
    char ref_window[CT_PROVENANCE_REF_WINDOW];
    char *git_dir = NULL;
    char *head_path = NULL;
    char *data = NULL;
    size_t size = 0u;
    size_t len;
    const char *hash = NULL;
    size_t hash_len = 0u;
    size_t needed;
    size_t i;

    if (repo_root == NULL || ar == NULL) {
        return NULL;
    }

    git_dir = provenance_arena_join(ar, repo_root, ".git");
    if (git_dir == NULL) {
        return NULL;
    }
    {
        size_t git_len = provenance_cstr_len(git_dir);

        if (git_len + 1u > sizeof(dir_window)) {
            return NULL;
        }
        for (i = 0u; i <= git_len; ++i) {
            dir_window[i] = git_dir[i];
        }
    }
    head_path = provenance_arena_join(ar, dir_window, "HEAD");
    if (head_path == NULL) {
        return NULL;
    }
    needed = provenance_cstr_len(head_path);
    if (needed + 1u > sizeof(path_window)) {
        return NULL;
    }
    for (i = 0u; i <= needed; ++i) {
        path_window[i] = head_path[i];
    }
    if (!platform_read_file(path_window, &data, &size)) {
        return NULL; /* no repository, or unreadable HEAD */
    }

    len = provenance_trim_end(data, size);
    if (len > 5u && data[0] == 'r' && data[1] == 'e' && data[2] == 'f' &&
        data[3] == ':' && data[4] == ' ') {
        /* Symbolic ref: read the ref file it names. */
        const char *ref = data + 5u;
        size_t ref_len = provenance_trim_end(ref, len - 5u);
        char *ref_path = NULL;
        char *ref_data = NULL;
        size_t ref_size = 0u;

        if (ref_len == 0u || ref_len + 1u > sizeof(ref_window)) {
            platform_internal_read_release(data);
            return NULL;
        }
        for (i = 0u; i < ref_len; ++i) {
            ref_window[i] = ref[i];
        }
        ref_window[ref_len] = '\0';
        platform_internal_read_release(data);
        data = NULL;

        ref_path = provenance_arena_join(ar, dir_window, ref_window);
        if (ref_path == NULL) {
            return NULL;
        }
        needed = provenance_cstr_len(ref_path);
        if (needed + 1u > sizeof(path_window)) {
            return NULL;
        }
        for (i = 0u; i <= needed; ++i) {
            path_window[i] = ref_path[i];
        }
        if (!platform_read_file(path_window, &ref_data, &ref_size)) {
            return NULL; /* packed-refs: documented limitation */
        }
        len = provenance_trim_end(ref_data, ref_size);
        if (!provenance_is_commit(ref_data, len)) {
            platform_internal_read_release(ref_data);
            return NULL;
        }
        hash = ref_data;
        hash_len = len;
        /* hash points into ref_data; the arena copy below happens
         * before the release. */
        {
            const char *copy = provenance_arena_strdup(ar, hash, hash_len);

            platform_internal_read_release(ref_data);
            return copy;
        }
    }

    /* Detached HEAD: the line is the hash itself. */
    if (!provenance_is_commit(data, len)) {
        platform_internal_read_release(data);
        return NULL;
    }
    hash = data;
    hash_len = len;
    {
        const char *copy = provenance_arena_strdup(ar, hash, hash_len);

        platform_internal_read_release(data);
        return copy;
    }
}

/* ------------------------------------------------------------------ */
/* Host description (best effort, environment)                         */
/* ------------------------------------------------------------------ */

const char *ct_provenance_host_description(void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    const char *value;

    if (ar == NULL) {
        return NULL;
    }
    value = platform_getenv("HOSTTYPE");
    if (value == NULL || value[0] == '\0') {
        value = platform_getenv("OSTYPE");
    }
    if (value == NULL || value[0] == '\0') {
        return NULL;
    }
    return provenance_arena_strdup(ar, value,
                                   provenance_cstr_len(value));
}

/* ------------------------------------------------------------------ */
/* run.json object text                                                */
/* ------------------------------------------------------------------ */

/* '"<escaped>"' for a string, 'null' for NULL. */
static bool provenance_json_string(SC_Buffer *buffer, const char *text)
{
    if (text == NULL) {
        return sc_buffer_append(buffer, "null", 4u) == SC_OK;
    }
    if (sc_buffer_append(buffer, "\"", 1u) != SC_OK) {
        return false;
    }
    if (!ct_json_escape(buffer, text)) {
        return false;
    }
    return sc_buffer_append(buffer, "\"", 1u) == SC_OK;
}

static bool provenance_put(SC_Buffer *buffer, const char *text)
{
    size_t len = provenance_cstr_len(text);

    return sc_buffer_append(buffer, text, len) == SC_OK;
}

const char *ct_provenance_run_json(const char *repo_commit,
                                   const char *host_description,
                                   const char *compiler_versions,
                                   void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    SC_Buffer buffer;
    SC_Bytes bytes;
    char *text;

    if (ar == NULL) {
        return NULL;
    }
    if (sc_buffer_init(&buffer, ar, 256u) != SC_OK) {
        return NULL;
    }
    if (!provenance_put(&buffer, "{\"repository_commit\":") ||
        !provenance_json_string(&buffer, repo_commit) ||
        !provenance_put(&buffer, ",\"host_description\":") ||
        !provenance_json_string(&buffer, host_description) ||
        !provenance_put(&buffer, ",\"compiler_versions\":") ||
        !provenance_json_string(&buffer, compiler_versions) ||
        !provenance_put(&buffer, ",\"harness_version\":") ||
        !provenance_json_string(&buffer, ct_harness_version) ||
        !provenance_put(&buffer, "}\n")) {
        return NULL;
    }
    bytes = sc_buffer_bytes(&buffer);
    if (bytes.length == 0u || bytes.length + 1u < bytes.length) {
        return NULL;
    }
    text = provenance_arena_strdup(ar, (const char *)bytes.data,
                                   bytes.length);
    return text;
}
