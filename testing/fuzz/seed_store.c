/*
 * testing/fuzz/seed_store.c — the append-only seed archive
 * (architecture section 12; fuzz_internal.h contract).
 *
 * One "generator seed" line per archived generated input. The
 * append entry points (generator_seed_store_append in generator.c
 * for the public contract, ct_seed_store_append here for the
 * internal mirror) never rewrite the file; the readers count and
 * load the last N records without touching it.
 *
 * The store is the LOCAL campaign archive scripts/run_fuzz.sh
 * reports from; it is not part of any test verdict.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/fuzz/fuzz_internal.h"

#include "testing/include/generator.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/memory.h"

#include <stddef.h>

/* The read-arena release channel (testing/platform/platform.c). */
void platform_internal_read_release(char *data);

/* ---- append (internal mirror) ------------------------------------------ */

bool ct_seed_store_append(const char *path, const char *generator,
                          uint64_t seed)
{
    return generator_seed_store_append(path, generator, seed);
}

/* ---- count ---------------------------------------------------------------- */

size_t ct_seed_store_count(const char *path)
{
    char *data = NULL;
    size_t size = 0u;
    size_t lines = 0u;
    size_t i;

    if (path == NULL || !platform_read_file(path, &data, &size)) {
        return 0u; /* missing file: an empty store */
    }
    for (i = 0u; i < size; ++i) {
        if (data[i] == '\n') {
            ++lines;
        }
    }
    /* A trailing line without its newline still counts. */
    if (size != 0u && data[size - 1u] != '\n') {
        ++lines;
    }
    platform_internal_read_release(data);
    return lines;
}

/* ---- load last N ----------------------------------------------------------- */

/*
 * Parses one "generator seed" line [begin, end). Returns false when
 * the line does not match the format.
 */
static bool ct_seed_line_parse(const char *begin, size_t length,
                               CtSeedRecord *out, SC_Arena *ar)
{
    size_t i = 0u;
    size_t gen_len = 0u;
    uint64_t seed = 0u;
    char *name;

    while (i < length && begin[i] != ' ') {
        ++i;
    }
    gen_len = i;
    if (gen_len == 0u || i + 1u >= length) {
        return false;
    }
    ++i; /* the space */
    if (i >= length) {
        return false;
    }
    while (i < length) {
        unsigned digit;

        if (begin[i] < '0' || begin[i] > '9') {
            return false;
        }
        digit = (unsigned)(begin[i] - '0');
        if (seed > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        seed = seed * 10u + digit;
        ++i;
    }
    name = (char *)sc_arena_alloc(ar, gen_len + 1u, (size_t)1u);
    if (name == NULL) {
        return false;
    }
    for (i = 0u; i < gen_len; ++i) {
        name[i] = begin[i];
    }
    name[gen_len] = '\0';
    out->generator = name;
    out->seed = seed;
    return true;
}

bool ct_seed_store_load_last(const char *path, size_t count,
                             CtSeedRecord **records_out,
                             size_t *records_count_out,
                             size_t *malformed_out, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char *data = NULL;
    size_t size = 0u;
    size_t total = 0u;
    size_t malformed = 0u;
    size_t i;
    /* Line index by start offset: arena scratch. */
    size_t *starts = NULL;
    size_t *lengths = NULL;
    size_t line_count = 0u;
    CtSeedRecord *records = NULL;
    size_t kept = 0u;
    size_t first;

    if (records_out == NULL || records_count_out == NULL ||
        malformed_out == NULL || arena == NULL) {
        return false;
    }
    *records_out = NULL;
    *records_count_out = 0u;
    *malformed_out = 0u;
    if (path == NULL || !platform_read_file(path, &data, &size)) {
        return true; /* missing file: zero records */
    }

    /* Pass one: line boundaries. */
    if (size != 0u) {
        starts = (size_t *)sc_arena_alloc(
            ar, (size + 1u) * sizeof(size_t), (size_t)_Alignof(size_t));
        lengths = (size_t *)sc_arena_alloc(
            ar, (size + 1u) * sizeof(size_t), (size_t)_Alignof(size_t));
        if (starts == NULL || lengths == NULL) {
            platform_internal_read_release(data);
            return false;
        }
        {
            size_t line_start = 0u;

            for (i = 0u; i < size; ++i) {
                if (data[i] == '\n') {
                    if (i > line_start) {
                        starts[line_count] = line_start;
                        lengths[line_count] = i - line_start;
                        ++line_count;
                    }
                    line_start = i + 1u;
                }
            }
            if (line_start < size) {
                starts[line_count] = line_start;
                lengths[line_count] = size - line_start;
                ++line_count;
            }
        }
    }

    records = (CtSeedRecord *)sc_arena_alloc(
        ar, line_count * sizeof(CtSeedRecord),
        (size_t)_Alignof(CtSeedRecord));
    if (line_count != 0u && records == NULL) {
        platform_internal_read_release(data);
        return false;
    }

    /* Pass two: parse every line; keep the requested tail. */
    total = line_count;
    first = count < total ? total - count : 0u;
    for (i = 0u; i < total; ++i) {
        CtSeedRecord parsed;

        sc_memset(&parsed, 0, sizeof(parsed));
        if (!ct_seed_line_parse(data + starts[i], lengths[i],
                                &parsed, ar)) {
            ++malformed;
            continue;
        }
        if (i >= first) {
            records[kept] = parsed;
            ++kept;
        }
    }
    platform_internal_read_release(data);

    *records_out = records;
    *records_count_out = kept;
    *malformed_out = malformed;
    return true;
}
