/*
 * testing/corpus/import.c — import.properties provenance reader
 * (c23-compiler-testing-architecture.md sections 3, 7).
 *
 * An imported corpus directory (testing/suites/imported/<suite>) may
 * carry an import.properties file recording upstream_repository,
 * upstream_revision, upstream_license, import_date, and local_patches
 * so imported suites stay distinguishable from locally authored
 * tests. The frozen contract (manifest.h) is:
 *
 *   const char *manifest_import_provenance(const char *directory,
 *                                          void *arena);
 *
 * It returns the raw file contents arena copied from the caller's
 * arena, NUL terminated (the terminator is added; the raw bytes are
 * otherwise unmodified, comments included), and NULL when the file
 * is absent.
 *
 * Contract interpretation recorded here: the file is validated with
 * the same INI discipline as manifests (ct_ini_split_line from
 * testing/corpus/manifest.c: '#' comments, trimmed `key = value`
 * pairs, unique keys) restricted to the five documented keys. A file
 * that violates the discipline (malformed line, unknown key,
 * duplicate key) also yields NULL: the contract's only failure
 * channel is NULL, and an unvalidatable provenance record must not
 * enter run metadata silently. An unreadable file is reported the
 * same way as an absent one.
 *
 * No heap, no stdio, no OS headers; reads go through
 * platform_read_file and the owned buffer is released through
 * platform_internal_read_release (prototype declared locally, see
 * the note in testing/corpus/manifest.c).
 */

#include "testing/include/manifest.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/memory.h"

#include <stddef.h>

/* See the file header: the documented release channel for
 * platform_read_file buffers. */
void platform_internal_read_release(char *data);

/* The pure INI line scanner implemented in testing/corpus/manifest.c
 * (prototype declared locally; the frozen headers own the public
 * surface). */
int ct_ini_split_line(const char *line, size_t length,
                      const char **key_out, size_t *key_len_out,
                      const char **value_out, size_t *value_len_out);

/* The five documented import.properties keys. */
static const char *const import_key_names[5] = {
    "upstream_repository",
    "upstream_revision",
    "upstream_license",
    "import_date",
    "local_patches"
};

static size_t import_cstr_len(const char *s)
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

static bool import_span_equals(const char *span, size_t len,
                               const char *literal)
{
    size_t lit_len = import_cstr_len(literal);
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

static int import_key_index(const char *key, size_t len)
{
    int i;

    for (i = 0; i < 5; ++i) {
        if (import_span_equals(key, len, import_key_names[i])) {
            return i;
        }
    }
    return -1;
}

/*
 * Validates the INI discipline over the whole file: returns true when
 * every non-blank line is one of the five documented keys, each at
 * most once.
 */
static bool import_validate(const char *data, size_t size)
{
    size_t pos = 0u;
    uint8_t seen = 0u;

    while (pos < size) {
        const char *line = data + pos;
        size_t line_len = 0u;
        const char *key = NULL;
        const char *value = NULL;
        size_t key_len = 0u;
        size_t value_len = 0u;
        int split;
        int index;

        while (pos + line_len < size && data[pos + line_len] != '\n') {
            ++line_len;
        }
        split = ct_ini_split_line(line, line_len, &key, &key_len,
                                  &value, &value_len);
        if (split == 0) {
            goto next_line;
        }
        if (split < 0) {
            return false; /* malformed line */
        }
        index = import_key_index(key, key_len);
        if (index < 0) {
            return false; /* unknown key */
        }
        if ((seen & (uint8_t)(1u << index)) != 0u) {
            return false; /* duplicate key */
        }
        seen |= (uint8_t)(1u << index);

next_line:
        pos += line_len;
        if (pos < size) {
            ++pos; /* the '\n' */
        }
    }
    return true;
}

const char *manifest_import_provenance(const char *directory, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char *file_data = NULL;
    size_t file_size = 0u;
    char *path;
    char *copy;
    size_t capacity;
    size_t needed;
    size_t i;

    if (directory == NULL || ar == NULL) {
        return NULL;
    }

    /* Exact-size arena buffer, then platform_path_join into it (the
     * join cannot truncate by construction; see manifest.c). */
    capacity = import_cstr_len(directory) +
               import_cstr_len("import.properties") + 2u;
    path = (char *)sc_arena_alloc(ar, capacity, (size_t)1u);
    if (path == NULL) {
        return NULL;
    }
    needed = platform_path_join(directory, "import.properties", path,
                                capacity);
    if (needed == (size_t)-1 || needed > capacity) {
        return NULL;
    }

    if (!platform_read_file(path, &file_data, &file_size)) {
        return NULL; /* absent or unreadable */
    }
    if (!import_validate(file_data, file_size)) {
        platform_internal_read_release(file_data);
        return NULL; /* violates the INI discipline */
    }

    copy = (char *)sc_arena_alloc(ar, file_size + 1u, (size_t)1u);
    if (copy == NULL) {
        platform_internal_read_release(file_data);
        return NULL;
    }
    for (i = 0u; i < file_size; ++i) {
        copy[i] = file_data[i];
    }
    copy[file_size] = '\0';
    platform_internal_read_release(file_data);
    return copy;
}
