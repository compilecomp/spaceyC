/*
 * testing/corpus/manifest.c — manifest parsing and discovery
 * (c23-compiler-testing-architecture.md sections 3, 7).
 *
 * A .ctest file is a declarative INI style document (manifest.h
 * documents the frozen grammar). This file implements:
 *
 *   - manifest_load: one file -> TestManifest, every string arena
 *     copied from the caller's arena parameter, every diagnostic
 *     returned through status + message_out (never printed);
 *   - manifest_discover: recursive *.ctest walk over one root with a
 *     suite filter, malformed manifests collected as messages and
 *     skipped (discovery must continue), results sorted by id;
 *   - ct_ini_split_line: the one pure INI line scanner shared with
 *     import.c (declared locally in each consumer because the frozen
 *     headers own the public surface).
 *
 * Format decisions (manifest.h grammar, restated exactly):
 *   - '#' starts a comment that ends the line, anywhere in the line.
 *   - Blank and comment-only lines are ignored; '\r' is trimmed so
 *     CRLF files parse.
 *   - Every other line must be `key = value`; a line without '=',
 *     an empty key, or an empty (after trim) value is a syntax error.
 *   - Keys are unique (duplicate = syntax error) and drawn from the
 *     fourteen documented keys; anything else is a syntax error.
 *   - Booleans are exactly `true`/`false`.
 *   - optimization is a comma list; each element is trimmed and
 *     parsed with optimization_level_parse; repeated levels are
 *     stored once (set semantics, documented).
 *   - kind is parsed with test_kind_parse; expected_compile is
 *     exactly `success` or `failure`.
 *   - id and source are required (MANIFEST_E_MISSING); xfail = true
 *     without xfail_reason is MANIFEST_E_CONFLICT.
 *   - Defaults when absent: standard "c23" (documented in the frozen
 *     header), timeout_ms 10000, differential/requires_runtime/xfail
 *     false, optimization_count 0 (runner default), category/tags/
 *     xfail_reason NULL, has_expected_compile/has_expected_exit
 *     false. kind has no documented default and the TestKind enum
 *     has no NONE value; an absent kind is bridged to
 *     TEST_COMPILE_PASS (the minimal documented expectation) and
 *     recorded here as a contract interpretation, not a computation.
 *
 * Ownership: the manifest owns nothing; manifest_destroy only clears
 * the pointers (arena rewind is the normal release path).
 *
 * No heap, no stdio, no OS headers. <string.h> is not included
 * because -Iscstd shadows it; byte helpers are local (same
 * convention as testing/compiler/flags.c). File reads go through
 * platform_read_file; the returned owned buffer is released through
 * platform_internal_read_release (platform.h is frozen and declares
 * no destroy entry point; that release function is the documented
 * channel in testing/platform/platform.c, so its prototype is
 * declared locally instead of including the platform-internal
 * header).
 */

#include "testing/include/manifest.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/memory.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local constants                                                     */
/* ------------------------------------------------------------------ */

#define CT_MANIFEST_PATH_WINDOW ((size_t)4096u)
#define CT_MANIFEST_NAME_WINDOW ((size_t)1024u)
#define CT_MANIFEST_DEFAULT_TIMEOUT_MS ((uint64_t)10000u)

/*
 * Discovery recursion bound. Symlinked directories are not descended
 * (the platform lister reports them as non-directories), so this cap
 * only bounds pathological deep trees; at the cap discovery stops
 * descending and keeps reporting the files it already found.
 */
#define CT_DISCOVER_MAX_DEPTH ((size_t)16u)

/* Releases a platform_read_file buffer (see the file header). */
void platform_internal_read_release(char *data);

/*
 * The pure INI line scanner, shared with testing/corpus/import.c.
 * Scans one logical line [line, line+length):
 *   1   valid `key = value` pair (both spans trimmed, non-empty);
 *   0   blank or comment-only line;
 *  -1   malformed (no '=', empty key, or empty value).
 * Nothing is written; the spans point into the caller's buffer.
 * '#' ends the logical line wherever it appears.
 */
int ct_ini_split_line(const char *line, size_t length,
                      const char **key_out, size_t *key_len_out,
                      const char **value_out, size_t *value_len_out);

/* ------------------------------------------------------------------ */
/* Local byte and arena helpers                                        */
/* ------------------------------------------------------------------ */

static bool manifest_is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static size_t manifest_cstr_len(const char *s)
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

static bool manifest_span_equals(const char *span, size_t len,
                                 const char *literal)
{
    size_t lit_len = manifest_cstr_len(literal);
    size_t i;

    if (len != lit_len) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        if (span[i] != literal[i]) {
            return false;
        }
    }
    return true;
}

/* strcmp semantics over NUL terminated strings (unsigned bytes). */
static int manifest_cstr_compare(const char *a, const char *b)
{
    size_t i = 0u;

    while (a[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

/* Arena copies one span plus a terminator; NULL on exhaustion. */
static char *manifest_arena_strdup(SC_Arena *arena, const char *text,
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
 * Joins dir and name into one arena-owned NUL terminated string via
 * platform_path_join. The buffer is sized exactly (dir + separator +
 * name + terminator) before the call, so the join cannot truncate.
 * NULL on NULL inputs, length overflow, or arena exhaustion.
 */
static char *manifest_arena_join(SC_Arena *arena, const char *dir,
                                 const char *name)
{
    size_t dir_len = manifest_cstr_len(dir);
    size_t name_len = manifest_cstr_len(name);
    size_t capacity;
    char *joined;
    size_t needed;

    if (dir == NULL || name == NULL) {
        return NULL;
    }
    if (!sc_checked_add(dir_len, name_len, &capacity) ||
        !sc_checked_add(capacity, 2u, &capacity)) {
        return NULL;
    }
    joined = (char *)sc_arena_alloc(arena, capacity, (size_t)1u);
    if (joined == NULL) {
        return NULL;
    }
    needed = platform_path_join(dir, name, joined, capacity);
    if (needed == (size_t)-1 || needed > capacity) {
        return NULL; /* cannot happen by construction; stays checked */
    }
    return joined;
}

/* ------------------------------------------------------------------ */
/* Diagnostic message builder (arena owned, no stdio)                 */
/* ------------------------------------------------------------------ */

typedef struct {
    SC_Arena *arena;
    char *data;
    size_t len;
    size_t cap;
    bool failed;
} ManifestMsgBuilder;

static void manifest_msg_init(ManifestMsgBuilder *b, SC_Arena *arena)
{
    b->arena = arena;
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
    b->failed = false;
}

static void manifest_msg_reserve(ManifestMsgBuilder *b, size_t extra)
{
    if (b->failed) {
        return;
    }
    if (b->data == NULL) {
        b->cap = 64u;
        b->data = (char *)sc_arena_alloc(b->arena, b->cap, (size_t)1u);
        if (b->data == NULL) {
            b->failed = true;
            return;
        }
    }
    while (b->len + extra + 1u > b->cap) {
        char *grown;
        size_t new_cap = b->cap * 2u;

        if (new_cap < b->cap) { /* size_t doubling overflow */
            b->failed = true;
            return;
        }
        grown = (char *)sc_arena_alloc(b->arena, new_cap, (size_t)1u);
        if (grown == NULL) {
            b->failed = true;
            return;
        }
        sc_memcpy(grown, b->data, b->len);
        b->data = grown;
        b->cap = new_cap;
    }
}

static void manifest_msg_put_span(ManifestMsgBuilder *b, const char *text,
                                  size_t len)
{
    size_t i;

    manifest_msg_reserve(b, len);
    if (b->failed) {
        return;
    }
    for (i = 0u; i < len; ++i) {
        b->data[b->len + i] = text[i];
    }
    b->len += len;
}

static void manifest_msg_puts(ManifestMsgBuilder *b, const char *text)
{
    manifest_msg_put_span(b, text, manifest_cstr_len(text));
}

static void manifest_msg_put_u64(ManifestMsgBuilder *b, uint64_t value)
{
    char digits[20];
    size_t count = 0u;

    do {
        digits[count] = (char)('0' + (value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));

    manifest_msg_reserve(b, count);
    if (b->failed) {
        return;
    }
    while (count != 0u) {
        b->data[b->len] = digits[count - 1u];
        ++b->len;
        --count;
    }
}

/* "line <n>: " prefix used by every per-line diagnostic. */
static void manifest_msg_line(ManifestMsgBuilder *b, size_t line_no)
{
    manifest_msg_puts(b, "line ");
    manifest_msg_put_u64(b, (uint64_t)line_no);
    manifest_msg_puts(b, ": ");
}

/*
 * Finishes the message (in-place terminator; the buffer is already
 * arena memory) and reports the failure: the manifest is zeroed and
 * the status returned. *message_out is NULL under arena exhaustion
 * (the status stays authoritative).
 */
static ManifestStatus manifest_load_fail(TestManifest *manifest_out,
                                         ManifestStatus status,
                                         ManifestMsgBuilder *b,
                                         const char **message_out)
{
    sc_memset(manifest_out, 0, sizeof(*manifest_out));
    if (message_out == NULL) {
        return status;
    }
    if (b->failed || b->data == NULL) {
        *message_out = NULL;
        return status;
    }
    b->data[b->len] = '\0';
    *message_out = b->data;
    return status;
}

/* ------------------------------------------------------------------ */
/* INI line scanner (shared with import.c)                            */
/* ------------------------------------------------------------------ */

int ct_ini_split_line(const char *line, size_t length,
                      const char **key_out, size_t *key_len_out,
                      const char **value_out, size_t *value_len_out)
{
    size_t begin = 0u;
    size_t end = length;
    size_t eq = 0u;
    size_t sep = 0u;
    size_t i;
    bool have_eq = false;

    /* '#' ends the logical line wherever it appears. */
    for (i = 0u; i < end; ++i) {
        if (line[i] == '#') {
            end = i;
            break;
        }
    }
    while (begin < end && manifest_is_blank(line[begin])) {
        ++begin;
    }
    while (end > begin && manifest_is_blank(line[end - 1u])) {
        --end;
    }
    if (begin == end) {
        return 0; /* blank or comment-only */
    }
    for (i = begin; i < end; ++i) {
        if (line[i] == '=') {
            eq = i;
            have_eq = true;
            break;
        }
    }
    if (!have_eq) {
        return -1;
    }
    /* The whole line was already right-trimmed, so the value can
     * only be empty when nothing follows the separator. */
    if (eq + 1u == end) {
        return -1; /* empty value */
    }
    sep = eq; /* remember the '=' index; the key trim moves below */
    while (begin < eq && manifest_is_blank(line[eq - 1u])) {
        --eq;
    }
    if (begin == eq) {
        return -1; /* empty key */
    }
    *key_out = line + begin;
    *key_len_out = eq - begin;
    *value_out = line + sep + 1u; /* past the '=' */
    while (*value_out < line + end && manifest_is_blank(**value_out)) {
        ++*value_out;
    }
    *value_len_out = (size_t)(line + end - *value_out);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Value parsers                                                       */
/* ------------------------------------------------------------------ */

static bool manifest_parse_bool(const char *value, size_t len, bool *out)
{
    if (manifest_span_equals(value, len, "true")) {
        *out = true;
        return true;
    }
    if (manifest_span_equals(value, len, "false")) {
        *out = false;
        return true;
    }
    return false;
}

static bool manifest_parse_u64(const char *value, size_t len,
                               uint64_t *out)
{
    uint64_t v = 0u;
    size_t i;

    if (len == 0u) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)value[i];
        uint64_t digit;

        if (c < (unsigned char)'0' || c > (unsigned char)'9') {
            return false;
        }
        digit = (uint64_t)(c - (unsigned char)'0');
        if (v > (UINT64_MAX - digit) / 10u) {
            return false; /* overflow */
        }
        v = v * 10u + digit;
    }
    *out = v;
    return true;
}

static bool manifest_parse_i32(const char *value, size_t len, int *out)
{
    uint64_t limit;
    uint64_t v = 0u;
    size_t i = 0u;
    bool negative = false;

    if (len == 0u) {
        return false;
    }
    if (value[0] == '-') {
        negative = true;
        i = 1u;
    }
    if (i == len) {
        return false;
    }
    limit = negative ? 2147483648u : 2147483647u;
    for (; i < len; ++i) {
        unsigned char c = (unsigned char)value[i];
        uint64_t digit;

        if (c < (unsigned char)'0' || c > (unsigned char)'9') {
            return false;
        }
        digit = (uint64_t)(c - (unsigned char)'0');
        if (v > (limit - digit) / 10u) {
            return false; /* out of int range */
        }
        v = v * 10u + digit;
    }
    if (negative) {
        *out = (int)(-(int64_t)v);
    } else {
        *out = (int)v;
    }
    return true;
}

/*
 * Parses the optimization comma list into the manifest's fixed level
 * array. Elements are trimmed; empty elements and unknown spellings
 * are rejected; a repeated level is stored once (set semantics).
 * The failing element span is reported through bad_elem/bad_len.
 */
static bool manifest_parse_optimization(const char *value, size_t len,
                                        TestManifest *m,
                                        const char **bad_elem,
                                        size_t *bad_len)
{
    bool seen[OPT_COUNT] = {false};
    size_t cursor = 0u;

    m->optimization_count = 0u;
    while (cursor <= len) {
        size_t begin = cursor;
        size_t end = cursor;
        OptimizationLevel level;

        while (end < len && value[end] != ',') {
            ++end;
        }
        while (begin < end && manifest_is_blank(value[begin])) {
            ++begin;
        }
        while (end > begin && manifest_is_blank(value[end - 1u])) {
            --end;
        }
        if (begin == end) {
            *bad_elem = value + cursor;
            *bad_len = 0u;
            return false; /* empty element */
        }
        if (!optimization_level_parse(value + begin, end - begin,
                                      &level)) {
            *bad_elem = value + begin;
            *bad_len = end - begin;
            return false;
        }
        if (!seen[level]) {
            seen[level] = true;
            m->optimization_levels[m->optimization_count] = level;
            ++m->optimization_count;
        }
        if (end >= len) {
            break;
        }
        cursor = end + 1u;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Key table                                                           */
/* ------------------------------------------------------------------ */

enum {
    MK_ID = 0,
    MK_SOURCE,
    MK_CATEGORY,
    MK_STANDARD,
    MK_KIND,
    MK_EXPECTED_COMPILE,
    MK_EXPECTED_EXIT,
    MK_OPTIMIZATION,
    MK_DIFFERENTIAL,
    MK_REQUIRES_RUNTIME,
    MK_TIMEOUT_MS,
    MK_XFAIL,
    MK_XFAIL_REASON,
    MK_TAGS,
    MK_KEY_COUNT
};

static const char *const manifest_key_names[MK_KEY_COUNT] = {
    "id", "source", "category", "standard", "kind",
    "expected_compile", "expected_exit", "optimization",
    "differential", "requires_runtime", "timeout_ms", "xfail",
    "xfail_reason", "tags"
};

static int manifest_key_index(const char *key, size_t len)
{
    int i;

    for (i = 0; i < MK_KEY_COUNT; ++i) {
        if (manifest_span_equals(key, len, manifest_key_names[i])) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* manifest_load                                                       */
/* ------------------------------------------------------------------ */

const char *manifest_status_name(ManifestStatus status)
{
    switch (status) {
    case MANIFEST_OK:
        return "MANIFEST_OK";
    case MANIFEST_E_IO:
        return "MANIFEST_E_IO";
    case MANIFEST_E_SYNTAX:
        return "MANIFEST_E_SYNTAX";
    case MANIFEST_E_MISSING:
        return "MANIFEST_E_MISSING";
    case MANIFEST_E_CONFLICT:
        return "MANIFEST_E_CONFLICT";
    default:
        return "MANIFEST_E_UNKNOWN";
    }
}

/*
 * Directory span of a manifest path: everything through the last '/',
 * or "." when the path has no separator. The span is copied into the
 * caller's window and NUL terminated.
 */
static bool manifest_dir_window(const char *path, char *window,
                                size_t capacity, size_t *len_out)
{
    size_t path_len = manifest_cstr_len(path);
    size_t last = path_len;
    size_t i;

    for (i = 0u; i < path_len; ++i) {
        if (path[i] == '/') {
            last = i + 1u;
        }
    }
    if (last == path_len) {
        if (capacity < 2u) {
            return false;
        }
        window[0] = '.';
        window[1] = '\0';
        *len_out = 1u;
        return true;
    }
    if (last + 1u > capacity) {
        return false;
    }
    for (i = 0u; i < last; ++i) {
        window[i] = path[i];
    }
    window[last] = '\0';
    *len_out = last;
    return true;
}

ManifestStatus manifest_load(const char *manifest_path,
                             TestManifest *manifest_out,
                             const char **message_out,
                             void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    ManifestMsgBuilder b;
    char dir_window[CT_MANIFEST_PATH_WINDOW];
    char name_window[CT_MANIFEST_NAME_WINDOW];
    char *file_data = NULL;
    size_t file_size = 0u;
    size_t dir_len = 0u;
    TestManifest m;
    uint16_t seen = 0u;
    size_t pos = 0u;
    size_t line_no = 1u;

    if (message_out != NULL) {
        *message_out = NULL;
    }
    if (manifest_out == NULL) {
        return MANIFEST_E_IO; /* nothing to zero or report into */
    }
    sc_memset(manifest_out, 0, sizeof(*manifest_out));
    manifest_msg_init(&b, ar);

    if (manifest_path == NULL || ar == NULL) {
        manifest_msg_puts(&b, "manifest path or arena is NULL");
        return manifest_load_fail(manifest_out, MANIFEST_E_IO, &b,
                                  message_out);
    }
    if (!manifest_dir_window(manifest_path, dir_window,
                             sizeof(dir_window), &dir_len)) {
        manifest_msg_puts(&b, "manifest path too long: '");
        manifest_msg_puts(&b, manifest_path);
        manifest_msg_puts(&b, "'");
        return manifest_load_fail(manifest_out, MANIFEST_E_IO, &b,
                                  message_out);
    }
    if (!platform_read_file(manifest_path, &file_data, &file_size)) {
        manifest_msg_puts(&b, "cannot read '");
        manifest_msg_puts(&b, manifest_path);
        manifest_msg_puts(&b, "'");
        return manifest_load_fail(manifest_out, MANIFEST_E_IO, &b,
                                  message_out);
    }

    sc_memset(&m, 0, sizeof(m));
    while (pos < file_size) {
        const char *line = file_data + pos;
        size_t line_len = 0u;
        const char *key = NULL;
        const char *value = NULL;
        size_t key_len = 0u;
        size_t value_len = 0u;
        int split;
        int key_index;

        while (pos + line_len < file_size &&
               file_data[pos + line_len] != '\n') {
            ++line_len;
        }
        split = ct_ini_split_line(line, line_len, &key, &key_len,
                                  &value, &value_len);
        if (split == 0) {
            goto next_line;
        }
        if (split < 0) {
            manifest_msg_line(&b, line_no);
            manifest_msg_puts(&b, "malformed line (expected 'key = value')");
            platform_internal_read_release(file_data);
            return manifest_load_fail(manifest_out, MANIFEST_E_SYNTAX,
                                      &b, message_out);
        }
        key_index = manifest_key_index(key, key_len);
        if (key_index < 0) {
            manifest_msg_line(&b, line_no);
            manifest_msg_puts(&b, "unknown key '");
            manifest_msg_put_span(&b, key, key_len);
            manifest_msg_puts(&b, "'");
            platform_internal_read_release(file_data);
            return manifest_load_fail(manifest_out, MANIFEST_E_SYNTAX,
                                      &b, message_out);
        }
        if ((seen & (uint16_t)(1u << key_index)) != 0u) {
            manifest_msg_line(&b, line_no);
            manifest_msg_puts(&b, "duplicate key '");
            manifest_msg_put_span(&b, key, key_len);
            manifest_msg_puts(&b, "'");
            platform_internal_read_release(file_data);
            return manifest_load_fail(manifest_out, MANIFEST_E_SYNTAX,
                                      &b, message_out);
        }
        seen |= (uint16_t)(1u << key_index);

        switch (key_index) {
        case MK_ID:
            m.id = manifest_arena_strdup(ar, value, value_len);
            if (m.id == NULL) {
                goto arena_done;
            }
            break;
        case MK_SOURCE: {
            size_t i;

            if (value_len + 1u > sizeof(name_window)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "source name too long");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            for (i = 0u; i < value_len; ++i) {
                name_window[i] = value[i];
            }
            name_window[value_len] = '\0';
            if (value[0] == '/') {
                /* Absolute source paths are used verbatim. */
                m.source_path = manifest_arena_strdup(ar, value,
                                                      value_len);
            } else {
                m.source_path = manifest_arena_join(ar, dir_window,
                                                    name_window);
            }
            if (m.source_path == NULL) {
                goto arena_done;
            }
            break;
        }
        case MK_CATEGORY:
            m.category = manifest_arena_strdup(ar, value, value_len);
            if (m.category == NULL) {
                goto arena_done;
            }
            break;
        case MK_STANDARD:
            m.standard = manifest_arena_strdup(ar, value, value_len);
            if (m.standard == NULL) {
                goto arena_done;
            }
            break;
        case MK_KIND:
            if (!test_kind_parse(value, value_len, &m.kind)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad kind '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "'");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_EXPECTED_COMPILE:
            if (manifest_span_equals(value, value_len, "success")) {
                m.expected_compile_success = true;
                m.has_expected_compile = true;
            } else if (manifest_span_equals(value, value_len,
                                            "failure")) {
                m.expected_compile_success = false;
                m.has_expected_compile = true;
            } else {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b,
                                  "bad expected_compile '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b,
                                  "' (success | failure)");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_EXPECTED_EXIT:
            if (!manifest_parse_i32(value, value_len,
                                    &m.expected_program_exit)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad expected_exit '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "'");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            m.has_expected_exit = true;
            break;
        case MK_OPTIMIZATION: {
            const char *bad_elem = NULL;
            size_t bad_len = 0u;

            if (!manifest_parse_optimization(value, value_len, &m,
                                             &bad_elem, &bad_len)) {
                manifest_msg_line(&b, line_no);
                if (bad_len == 0u) {
                    manifest_msg_puts(&b,
                                      "empty optimization level");
                } else {
                    manifest_msg_puts(&b,
                                      "bad optimization level '");
                    manifest_msg_put_span(&b, bad_elem, bad_len);
                    manifest_msg_puts(&b, "'");
                }
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        }
        case MK_DIFFERENTIAL:
            if (!manifest_parse_bool(value, value_len,
                                     &m.differential)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad differential '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "' (true | false)");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_REQUIRES_RUNTIME:
            if (!manifest_parse_bool(value, value_len,
                                     &m.requires_runtime)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad requires_runtime '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "' (true | false)");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_TIMEOUT_MS:
            if (!manifest_parse_u64(value, value_len,
                                    &m.timeout_ms)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad timeout_ms '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "'");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_XFAIL:
            if (!manifest_parse_bool(value, value_len, &m.xfail)) {
                manifest_msg_line(&b, line_no);
                manifest_msg_puts(&b, "bad xfail '");
                manifest_msg_put_span(&b, value, value_len);
                manifest_msg_puts(&b, "' (true | false)");
                platform_internal_read_release(file_data);
                return manifest_load_fail(manifest_out,
                                          MANIFEST_E_SYNTAX, &b,
                                          message_out);
            }
            break;
        case MK_XFAIL_REASON:
            m.xfail_reason = manifest_arena_strdup(ar, value, value_len);
            if (m.xfail_reason == NULL) {
                goto arena_done;
            }
            break;
        case MK_TAGS:
            m.tags = manifest_arena_strdup(ar, value, value_len);
            if (m.tags == NULL) {
                goto arena_done;
            }
            break;
        default:
            break; /* unreachable: key_index validated above */
        }

next_line:
        pos += line_len;
        if (pos < file_size) {
            ++pos; /* the '\n' */
        }
        ++line_no;
    }
    platform_internal_read_release(file_data);
    file_data = NULL;

    if (m.id == NULL) {
        manifest_msg_puts(&b, "missing required key 'id'");
        return manifest_load_fail(manifest_out, MANIFEST_E_MISSING, &b,
                                  message_out);
    }
    if (m.source_path == NULL) {
        manifest_msg_puts(&b, "missing required key 'source'");
        return manifest_load_fail(manifest_out, MANIFEST_E_MISSING, &b,
                                  message_out);
    }
    if (m.xfail && m.xfail_reason == NULL) {
        manifest_msg_puts(&b,
                          "xfail = true requires xfail_reason");
        return manifest_load_fail(manifest_out, MANIFEST_E_CONFLICT, &b,
                                  message_out);
    }

    /* Documented defaults (see the file header). */
    if (m.standard == NULL) {
        m.standard = manifest_arena_strdup(ar, "c23", 3u);
        if (m.standard == NULL) {
            goto arena_done;
        }
    }
    if ((seen & (uint16_t)(1u << MK_TIMEOUT_MS)) == 0u) {
        m.timeout_ms = CT_MANIFEST_DEFAULT_TIMEOUT_MS;
    }
    if ((seen & (uint16_t)(1u << MK_KIND)) == 0u) {
        m.kind = TEST_COMPILE_PASS;
    }

    *manifest_out = m;
    return MANIFEST_OK;

arena_done:
    /* Arena exhaustion while copying a value: the only channel is
     * the status; the message is dropped (documented). */
    if (file_data != NULL) {
        platform_internal_read_release(file_data);
    }
    manifest_msg_puts(&b, "arena exhausted while parsing '");
    manifest_msg_puts(&b, manifest_path);
    manifest_msg_puts(&b, "'");
    if (b.failed) {
        sc_memset(manifest_out, 0, sizeof(*manifest_out));
        if (message_out != NULL) {
            *message_out = NULL;
        }
        return MANIFEST_E_SYNTAX;
    }
    return manifest_load_fail(manifest_out, MANIFEST_E_SYNTAX, &b,
                              message_out);
}

void manifest_destroy(TestManifest *manifest)
{
    if (manifest == NULL) {
        return;
    }
    /*
     * The manifest owns nothing: every string lives in the caller's
     * arena and the normal release path is the arena rewind. Clearing
     * the pointers prevents use-after-rewind through a stale struct.
     */
    manifest->id = NULL;
    manifest->source_path = NULL;
    manifest->category = NULL;
    manifest->standard = NULL;
    manifest->xfail_reason = NULL;
    manifest->tags = NULL;
}

/* ------------------------------------------------------------------ */
/* Discovery                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    char *path;   /* arena owned directory path */
    size_t depth;
} ManifestDirEntry;

typedef struct {
    SC_Arena *arena;
    /* Current directory (stack window of the walk loop, valid for
     * the whole platform_list_directory call) and its depth. */
    const char *dir;
    size_t depth;
    /* Manifest array (arena grown, doubling). */
    TestManifest *items;
    size_t item_count;
    size_t item_cap;
    /* Error message array (arena grown, doubling). The elements are
     * const char * because manifest_load's diagnostics are const;
     * the frozen DiscoveryErrors type stores char ** and is filled
     * through one documented qualifier bridge at the end. */
    const char **messages;
    size_t msg_count;
    size_t msg_cap;
    /* Directory worklist (arena grown, doubling), LIFO. */
    ManifestDirEntry *dirs;
    size_t dir_count;
    size_t dir_cap;
    bool exhausted; /* arena ran out; the walk must stop */
} ManifestWalk;

/* Last-resort message when the arena is too exhausted to build one.
 * Static storage (outlives every arena) is deliberate: the caller
 * must still see that a manifest was skipped. */
static const char manifest_exhausted_message[] =
    "(manifest failed: caller arena exhausted)";

static bool manifest_grow_items(ManifestWalk *w)
{
    size_t new_cap = w->item_cap == 0u ? 8u : w->item_cap * 2u;
    TestManifest *grown;

    if (new_cap < w->item_cap) {
        w->exhausted = true;
        return false;
    }
    grown = (TestManifest *)sc_arena_alloc_zero(
        w->arena, new_cap * sizeof(TestManifest),
        (size_t)_Alignof(TestManifest));
    if (grown == NULL) {
        w->exhausted = true;
        return false;
    }
    if (w->item_count != 0u) {
        sc_memcpy(grown, w->items,
                  w->item_count * sizeof(TestManifest));
    }
    w->items = grown;
    w->item_cap = new_cap;
    return true;
}

static bool manifest_grow_messages(ManifestWalk *w)
{
    size_t new_cap = w->msg_cap == 0u ? 4u : w->msg_cap * 2u;
    const char **grown;

    if (new_cap < w->msg_cap) {
        w->exhausted = true;
        return false;
    }
    grown = (const char **)sc_arena_alloc_zero(
        w->arena, new_cap * sizeof(const char *),
        (size_t)_Alignof(const char *));
    if (grown == NULL) {
        w->exhausted = true;
        return false;
    }
    if (w->msg_count != 0u) {
        sc_memcpy(grown, w->messages, w->msg_count * sizeof(const char *));
    }
    w->messages = grown;
    w->msg_cap = new_cap;
    return true;
}

static bool manifest_grow_dirs(ManifestWalk *w)
{
    size_t new_cap = w->dir_cap == 0u ? 8u : w->dir_cap * 2u;
    ManifestDirEntry *grown;

    if (new_cap < w->dir_cap) {
        w->exhausted = true;
        return false;
    }
    grown = (ManifestDirEntry *)sc_arena_alloc_zero(
        w->arena, new_cap * sizeof(ManifestDirEntry),
        (size_t)_Alignof(ManifestDirEntry));
    if (grown == NULL) {
        w->exhausted = true;
        return false;
    }
    if (w->dir_count != 0u) {
        sc_memcpy(grown, w->dirs,
                  w->dir_count * sizeof(ManifestDirEntry));
    }
    w->dirs = grown;
    w->dir_cap = new_cap;
    return true;
}

static void manifest_walk_push_dir(ManifestWalk *w, char *path,
                                   size_t depth)
{
    if (w->dir_count == w->dir_cap && !manifest_grow_dirs(w)) {
        return; /* exhausted flagged by the grow helper */
    }
    w->dirs[w->dir_count].path = path;
    w->dirs[w->dir_count].depth = depth;
    ++w->dir_count;
}

/*
 * Visitor for one directory: subdirectories go on the worklist,
 * *.ctest files are parsed in place (no nested directory streams, so
 * the walk holds at most one open listing). Always returns true:
 * a malformed manifest is recorded and skipped because discovery
 * must continue.
 */
static bool manifest_discover_visitor(const char *name, bool is_dir,
                                      void *user)
{
    ManifestWalk *w = (ManifestWalk *)user;
    size_t name_len = manifest_cstr_len(name);

    if (w->exhausted) {
        return false; /* stop the listing; the walk reports failure */
    }
    if (is_dir) {
        if (w->depth + 1u <= CT_DISCOVER_MAX_DEPTH) {
            char *child = manifest_arena_join(w->arena, w->dir, name);

            if (child == NULL) {
                w->exhausted = true;
                return false;
            }
            manifest_walk_push_dir(w, child, w->depth + 1u);
        }
        return true;
    }
    if (name_len < 7u ||
        name[name_len - 6u] != '.' ||
        name[name_len - 5u] != 'c' ||
        name[name_len - 4u] != 't' ||
        name[name_len - 3u] != 'e' ||
        name[name_len - 2u] != 's' ||
        name[name_len - 1u] != 't') {
        return true; /* not a *.ctest file */
    }
    {
        char *manifest_path = manifest_arena_join(w->arena, w->dir,
                                                  name);
        TestManifest parsed;
        const char *message = NULL;
        ManifestStatus status;

        if (manifest_path == NULL) {
            w->exhausted = true;
            return false;
        }
        status = manifest_load(manifest_path, &parsed, &message,
                               (void *)w->arena);
        if (status == MANIFEST_OK) {
            if (w->item_count == w->item_cap &&
                !manifest_grow_items(w)) {
                return false;
            }
            w->items[w->item_count] = parsed;
            ++w->item_count;
        } else {
            if (w->msg_count == w->msg_cap &&
                !manifest_grow_messages(w)) {
                return false;
            }
            w->messages[w->msg_count] =
                message != NULL ? message : manifest_exhausted_message;
            ++w->msg_count;
        }
    }
    return true;
}

/*
 * Insertion sort by id. qsort is deliberately not used (task record:
 * deterministic, stable, no libc callback indirection); corpus sizes
 * are hundreds to low thousands, where insertion sort's O(n^2) bound
 * stays far below any measured budget.
 */
static void manifest_sort_by_id(TestManifest *items, size_t count)
{
    size_t i = 1u;

    while (i < count) {
        TestManifest key = items[i];
        size_t j = i;

        while (j > 0u &&
               manifest_cstr_compare(items[j - 1u].id, key.id) > 0) {
            items[j] = items[j - 1u];
            --j;
        }
        items[j] = key;
        ++i;
    }
}

bool manifest_discover(const char *root_dir, const char *suite_filter,
                       TestManifest **manifests_out, size_t *count_out,
                       DiscoveryErrors *bad_out, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char root_window[CT_MANIFEST_PATH_WINDOW];
    char window[CT_MANIFEST_PATH_WINDOW];
    ManifestWalk w;
    bool root_listed = false;

    if (manifests_out != NULL) {
        *manifests_out = NULL;
    }
    if (count_out != NULL) {
        *count_out = 0u;
    }
    if (bad_out != NULL) {
        bad_out->messages = NULL;
        bad_out->count = 0u;
    }
    if (root_dir == NULL || manifests_out == NULL || count_out == NULL ||
        bad_out == NULL || ar == NULL) {
        return false;
    }

    /*
     * Suite filter (frozen contract): when suite_name is given, only
     * <root>/testing/suites/<suite_name> is walked; otherwise root
     * itself is walked recursively.
     */
    {
        size_t needed;
        char suite_window[CT_MANIFEST_NAME_WINDOW];
        const char *segments[3];
        size_t seg_count = 0u;
        size_t used = 0u;
        size_t i;

        if (suite_filter != NULL) {
            size_t suite_len = manifest_cstr_len(suite_filter);

            if (suite_len + 1u > sizeof(suite_window)) {
                return false;
            }
            for (i = 0u; i < suite_len; ++i) {
                suite_window[i] = suite_filter[i];
            }
            suite_window[suite_len] = '\0';
            segments[seg_count++] = "testing";
            segments[seg_count++] = "suites";
            segments[seg_count++] = suite_window;
        }
        needed = manifest_cstr_len(root_dir);
        if (needed + 1u > sizeof(root_window)) {
            return false;
        }
        for (i = 0u; i <= needed; ++i) {
            root_window[i] = root_dir[i];
        }
        used = needed;
        for (i = 0u; i < seg_count; ++i) {
            const char *seg = segments[i];
            size_t seg_len = manifest_cstr_len(seg);
            size_t j;

            if (used != 0u && root_window[used - 1u] != '/') {
                if (used + 1u + 1u > sizeof(root_window)) {
                    return false;
                }
                root_window[used++] = '/';
            }
            if (used + seg_len + 1u > sizeof(root_window)) {
                return false;
            }
            for (j = 0u; j < seg_len; ++j) {
                root_window[used++] = seg[j];
            }
        }
        root_window[used] = '\0';
    }

    if (!platform_is_directory(root_window)) {
        return false;
    }

    sc_memset(&w, 0, sizeof(w));
    w.arena = ar;
    {
        char *root_copy = manifest_arena_strdup(ar, root_window,
                                                manifest_cstr_len(
                                                    root_window));

        if (root_copy == NULL) {
            return false;
        }
        manifest_walk_push_dir(&w, root_copy, 0u);
        if (w.exhausted) {
            return false;
        }
    }

    while (w.dir_count != 0u && !w.exhausted) {
        ManifestDirEntry entry = w.dirs[w.dir_count - 1u];
        size_t path_len = manifest_cstr_len(entry.path);
        size_t i;
        bool listed;

        --w.dir_count;
        if (path_len + 1u > sizeof(window)) {
            /* Cannot happen (paths were built inside 4096-byte joins
             * by construction); kept honest instead of truncating. */
            if (w.msg_count == w.msg_cap &&
                !manifest_grow_messages(&w)) {
                break;
            }
            w.messages[w.msg_count] = manifest_arena_strdup(
                ar, "(directory path too long)", 25u);
            if (w.messages[w.msg_count] == NULL) {
                w.exhausted = true;
                break;
            }
            ++w.msg_count;
            continue;
        }
        for (i = 0u; i <= path_len; ++i) {
            window[i] = entry.path[i];
        }
        w.dir = window;
        w.depth = entry.depth;
        listed = platform_list_directory(window, manifest_discover_visitor,
                                         &w);
        if (!listed) {
            if (!root_listed) {
                /* I/O error of the root itself: the documented
                 * false return. */
                return false;
            }
            if (w.msg_count == w.msg_cap &&
                !manifest_grow_messages(&w)) {
                break;
            }
            w.messages[w.msg_count] = manifest_arena_strdup(
                ar, "(directory could not be listed)", 32u);
            if (w.messages[w.msg_count] == NULL) {
                w.exhausted = true;
                break;
            }
            ++w.msg_count;
        } else {
            root_listed = true;
        }
    }

    if (w.exhausted) {
        return false;
    }

    manifest_sort_by_id(w.items, w.item_count);
    *manifests_out = w.items;
    *count_out = w.item_count;
    /*
     * Qualifier bridge (documented): the frozen DiscoveryErrors type
     * stores char ** while the diagnostics manifest_load returns are
     * const char *. Every message is arena owned and nothing ever
     * writes through this array, so the single pointer-type bridge
     * at the storage boundary is safe; the integer round trip keeps
     * -Wcast-qual honest instead of silently discarding the
     * qualifier.
     */
    bad_out->messages = (char **)(uintptr_t)w.messages;
    bad_out->count = w.msg_count;
    return true;
}
