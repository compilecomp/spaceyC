/*
 * testing/fuzz/emi.c — equivalence modulo input generator
 * (c23-compiler-testing-architecture.md section 12; wave 4, task
 * W4-T2).
 *
 * EMI contract: the transformed source must be TOKEN-IDENTICAL to its
 * input under whitespace normalization — comments become whitespace
 * (translation phase 3), whitespace runs separate tokens and carry no
 * meaning, and a backslash-newline pair splices away in phase 2. Any
 * observable difference in -E output is a candidate defect (or a
 * generator bug; see the self-check below).
 *
 * Transforms applied (seed-weighted, ALL token-preserving):
 *   - blank-line insertion (always applied at least once, which
 *     guarantees the output is byte-different from the input);
 *   - comment insertions (the edit inserts a block comment; the doc said line comments) at end of line;
 *   - block comments on their own lines;
 *   - whitespace reformatting inside SAFE spans (collapse, expand,
 *     tab/space swap);
 *   - backslash-newline splices inserted inside whitespace spans of
 *     at least two bytes (at least one space remains on each side, so
 *     no two tokens can ever merge).
 *
 * SAFE means: the span lies outside every string literal, character
 * literal, and comment, and no splice pair is part of it. A small
 * state machine finds newline offsets and safe spans before every
 * edit (offsets shift after each insertion, so the scan is redone per
 * operation; corpora are a few hundred bytes).
 *
 * SELF-CHECK: before writing, the generator compares the original
 * and transformed sources with emi_token_equal (the local splice- and
 * comment-aware normalizer below). A mismatch means a generator bug,
 * not a test verdict: generate returns false (infrastructure class)
 * and nothing is written.
 *
 * The same normalizer answer is exported for the self test:
 *   emi_test_corpus()      corpus 0 bytes (the test transforms this);
 *   emi_transform_source() the transform core, shared with generate;
 *   emi_token_equal()      the normalizer comparator.
 * They are declared locally for -Wmissing-prototypes and re-stated in
 * testing/fuzz/fuzz_internal.h for consumers.
 *
 * DETERMINISM: every choice derives from the seed through
 * generator_mix64 alone (same rng chain as custom23.c). Same seed,
 * byte-identical file.
 *
 * No heap, no stdio: the transformed bytes are assembled in an arena
 * scratch copy, verified, appended to an SC_Buffer, and written with
 * platform_write_file. No OS headers; <string.h> is not included
 * (-Iscstd shadows it), byte helpers are local.
 */

#include "testing/include/generator.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Seeded stream (generator_mix64 only; same chain as custom23.c)      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t state;
} EmiRng;

static void emi_rng_init(EmiRng *rng, uint64_t seed)
{
    rng->state = generator_mix64(seed);
}

static uint64_t emi_rng_next(EmiRng *rng)
{
    rng->state = generator_mix64(rng->state ^ 0x9e3779b97f4a7c15ULL);
    return rng->state;
}

/* Uniform draw below `bound` (bound >= 1), rejection sampled. */
static uint64_t emi_below(EmiRng *rng, uint64_t bound)
{
    uint64_t limit;
    uint64_t draw;

    if (bound <= 1u) {
        return 0u;
    }
    limit = UINT64_MAX - (UINT64_MAX % bound);
    for (;;) {
        draw = emi_rng_next(rng);
        if (draw < limit) {
            return draw % bound;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Embedded corpora (authored; no backslashes, well-formed literals)   */
/* ------------------------------------------------------------------ */

static const char EMI_CORPUS_DECLARATIONS[] =
    "typedef unsigned long ulong_t;\n"
    "int plain_counter;\n"
    "ulong_t wide_counter;\n"
    "const int *readonly_view;\n"
    "volatile int flags;\n"
    "double samples[64];\n"
    "char name[32];\n"
    "extern long shared_total;\n"
    "static unsigned module_local;\n"
    "int (*step)(int, double);\n"
    "void log_message(const char *text);\n"
    "static_assert(1, \"stable\");\n";

static const char EMI_CORPUS_MACROS[] =
    "#define LIMIT 64\n"
    "#define WIDE(x) x\n"
    "#define JOIN(a, b) a ## b\n"
    "#define TEXT(x) # x\n"
    "int joined[LIMIT];\n"
    "int pasted[JOIN(3, 2)];\n"
    "static_assert(1, TEXT(LIMIT is fine));\n"
    "#if LIMIT > 32\n"
    "int big_enough;\n"
    "#else\n"
    "int too_small;\n"
    "#endif\n"
    "#undef WIDE\n"
    "#define WIDE(x) W x\n"
    "int after_redefine;\n";

static const char EMI_CORPUS_TAGS[] =
    "struct node;\n"
    "union value;\n"
    "struct node *head;\n"
    "union value *current;\n"
    "typedef int length_t;\n"
    "length_t total;\n"
    "static_assert(7, \"lucky\");\n"
    "extern struct node *tail;\n"
    "int (*pipeline[8])(int);\n"
    "static int pair_a, pair_b, *pair_c;\n";

typedef struct {
    const char *data;
    size_t length;
} EmiCorpus;

static const EmiCorpus emi_corpora[] = {
    { EMI_CORPUS_DECLARATIONS, sizeof(EMI_CORPUS_DECLARATIONS) - 1u },
    { EMI_CORPUS_MACROS, sizeof(EMI_CORPUS_MACROS) - 1u },
    { EMI_CORPUS_TAGS, sizeof(EMI_CORPUS_TAGS) - 1u }
};

#define EMI_CORPUS_COUNT (sizeof(emi_corpora) / sizeof(emi_corpora[0]))

/* Edit headroom: bounded operations can never push the copy further
 * than this above the source length. */
#define EMI_SCRATCH_HEADROOM ((size_t)4096u)

/* ------------------------------------------------------------------ */
/* Scanner state machine (shared shape with the normalizer below)      */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t newline_offsets[256];  /* '\n' seen in normal state */
    size_t newline_count;
    size_t span_starts[256];      /* safe space/tab runs */
    size_t span_lengths[256];
    bool span_spliced[256];       /* the run contains a splice pair
                                     (still safe to REFORMAT whole,
                                     never safe to splice INSIDE) */
    size_t span_count;
} EmiScan;

/*
 * One pass over [data, data+len). Tracks string literals, character
 * literals, line comments, block comments, and backslash-newline
 * splices (skipped in every state; they never end a line comment).
 * Records newline offsets and maximal space/tab runs that lie in the
 * normal state and contain no splice byte. Arrays are capped; extra
 * entries are simply not recorded (the transform then uses the ones
 * it has).
 */
static void emi_scan(const char *data, size_t len, EmiScan *scan)
{
    size_t i = 0u;
    int state = 0; /* 0 normal, 1 string, 2 char, 3 line comment,
                      4 block comment */
    size_t span_start = 0u;
    bool in_span = false;
    bool span_spliced = false;

    scan->newline_count = 0u;
    scan->span_count = 0u;
    while (i < len) {
        char c = data[i];

        /* splice pair: skip in every state (never breaks a line
         * comment: the line continues; never ends a literal). Inside
         * an open whitespace span the pair is part of the run: the
         * run stays reformattable but must never host a second
         * splice (splitting an existing pair fabricated a \\ token —
         * wave 4 self-test finding). */
        if (c == '\\' && i + 1u < len && data[i + 1u] == '\n') {
            if (in_span) {
                span_spliced = true;
            }
            i += 2u;
            continue;
        }
        if (state == 0) {
            if (c == ' ' || c == '\t') {
                if (!in_span) {
                    in_span = true;
                    span_start = i;
                }
                i += 1u;
            } else {
                /*
                 * Every non-space byte closes the open span FIRST —
                 * including quote and comment openers (the wave 4
                 * self-test found the bug when an open span swallowed
                 * the string literal that followed it and a reformat
                 * then deleted the literal's bytes).
                 */
                if (in_span) {
                    if (scan->span_count <
                        (sizeof(scan->span_starts) /
                         sizeof(scan->span_starts[0]))) {
                        scan->span_starts[scan->span_count] = span_start;
                        scan->span_lengths[scan->span_count] =
                            i - span_start;
                        scan->span_spliced[scan->span_count] =
                            span_spliced;
                        scan->span_count += 1u;
                    }
                    in_span = false;
                    span_spliced = false;
                }
                if (c == '"') {
                    state = 1;
                    i += 1u;
                } else if (c == '\'') {
                    state = 2;
                    i += 1u;
                } else if (c == '/' && i + 1u < len &&
                           data[i + 1u] == '/') {
                    state = 3;
                    i += 2u;
                } else if (c == '/' && i + 1u < len &&
                           data[i + 1u] == '*') {
                    state = 4;
                    i += 2u;
                } else {
                    if (c == '\n') {
                        if (scan->newline_count <
                            (sizeof(scan->newline_offsets) /
                             sizeof(scan->newline_offsets[0]))) {
                            scan->newline_offsets[scan->newline_count] =
                                i;
                            scan->newline_count += 1u;
                        }
                    }
                    i += 1u;
                }
            }
        } else if (state == 1) {
            if (c == '\\') {
                i += 2u; /* escaped byte */
            } else if (c == '"') {
                state = 0;
                i += 1u;
            } else {
                i += 1u;
            }
        } else if (state == 2) {
            if (c == '\\') {
                i += 2u;
            } else if (c == '\'') {
                state = 0;
                i += 1u;
            } else {
                i += 1u;
            }
        } else if (state == 3) {
            if (c == '\n') {
                state = 0;
                if (scan->newline_count <
                    (sizeof(scan->newline_offsets) /
                     sizeof(scan->newline_offsets[0]))) {
                    scan->newline_offsets[scan->newline_count] = i;
                    scan->newline_count += 1u;
                }
                i += 1u;
            } else {
                i += 1u;
            }
        } else { /* state == 4 */
            if (c == '*' && i + 1u < len && data[i + 1u] == '/') {
                state = 0;
                i += 2u;
            } else {
                i += 1u;
            }
        }
    }
    if (in_span) {
        if (scan->span_count <
            (sizeof(scan->span_starts) /
             sizeof(scan->span_starts[0]))) {
            scan->span_starts[scan->span_count] = span_start;
            scan->span_lengths[scan->span_count] = len - span_start;
            scan->span_spliced[scan->span_count] = span_spliced;
            scan->span_count += 1u;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Local normalizer: token equality under whitespace normalization     */
/* ------------------------------------------------------------------ */

/*
 * Compares the token content of two byte strings: non-whitespace runs
 * must match exactly, in order; whitespace runs are dropped; comments
 * (line and block) are dropped as if whitespace (phase 3);
 * backslash-newline pairs splice (phase 2) WITHOUT breaking the run
 * they sit inside. String and character literals are compared as raw
 * bytes (their content is part of the token stream).
 */
bool emi_token_equal(const char *a, size_t alen,
                     const char *b, size_t blen);

bool emi_token_equal(const char *a, size_t alen,
                     const char *b, size_t blen)
{
    size_t i = 0u;
    size_t j = 0u;
    int sa = 0; /* states as in emi_scan */
    int sb = 0;

    for (;;) {
        char ca;
        char cb;

        /* advance a to the next non-dropped byte */
        for (;;) {
            if (i >= alen) {
                break;
            }
            ca = a[i];
            if (ca == '\\' && i + 1u < alen && a[i + 1u] == '\n') {
                i += 2u; /* splice: run continues */
                continue;
            }
            if (sa == 0) {
                if (ca == ' ' || ca == '\t' || ca == '\n' ||
                    ca == '\r' || ca == '\v' || ca == '\f') {
                    i += 1u;
                    continue;
                }
                if (ca == '/' && i + 1u < alen && a[i + 1u] == '/') {
                    sa = 3;
                    i += 2u;
                    continue;
                }
                if (ca == '/' && i + 1u < alen && a[i + 1u] == '*') {
                    sa = 4;
                    i += 2u;
                    continue;
                }
                break;
            }
            if (sa == 3) {
                if (ca == '\n') {
                    sa = 0;
                }
                i += 1u;
                continue;
            }
            if (sa == 4) {
                if (ca == '*' && i + 1u < alen && a[i + 1u] == '/') {
                    sa = 0;
                    i += 2u;
                } else {
                    i += 1u;
                }
                continue;
            }
            break; /* inside a literal: byte is significant */
        }
        /* advance b the same way */
        for (;;) {
            if (j >= blen) {
                break;
            }
            cb = b[j];
            if (cb == '\\' && j + 1u < blen && b[j + 1u] == '\n') {
                j += 2u;
                continue;
            }
            if (sb == 0) {
                if (cb == ' ' || cb == '\t' || cb == '\n' ||
                    cb == '\r' || cb == '\v' || cb == '\f') {
                    j += 1u;
                    continue;
                }
                if (cb == '/' && j + 1u < blen && b[j + 1u] == '/') {
                    sb = 3;
                    j += 2u;
                    continue;
                }
                if (cb == '/' && j + 1u < blen && b[j + 1u] == '*') {
                    sb = 4;
                    j += 2u;
                    continue;
                }
                break;
            }
            if (sb == 3) {
                if (cb == '\n') {
                    sb = 0;
                }
                j += 1u;
                continue;
            }
            if (sb == 4) {
                if (cb == '*' && j + 1u < blen && b[j + 1u] == '/') {
                    sb = 0;
                    j += 2u;
                } else {
                    j += 1u;
                }
                continue;
            }
            break;
        }
        if (i >= alen && j >= blen) {
            return true; /* both exhausted together */
        }
        if (i >= alen || j >= blen) {
            return false; /* one ended early */
        }
        ca = a[i];
        cb = b[j];
        if (ca != cb) {
            return false;
        }
        /* literal state transitions must stay in lockstep */
        if (sa == 0 && ca == '"') {
            sa = 1;
        } else if (sa == 1 && ca == '"') {
            sa = 0;
        } else if (sa == 0 && ca == '\'') {
            sa = 2;
        } else if (sa == 2 && ca == '\'') {
            sa = 0;
        }
        if (sb == 0 && cb == '"') {
            sb = 1;
        } else if (sb == 1 && cb == '"') {
            sb = 0;
        } else if (sb == 0 && cb == '\'') {
            sb = 2;
        } else if (sb == 2 && cb == '\'') {
            sb = 0;
        }
        /* escaped bytes inside literals consume two bytes at once */
        if ((sa == 1 || sa == 2) && ca == '\\' &&
            i + 1u < alen) {
            if (j + 1u >= blen || b[j + 1u] != a[i + 1u]) {
                return false;
            }
            i += 2u;
            j += 2u;
            continue;
        }
        if (sa != sb) {
            return false; /* literal/comment structure diverged */
        }
        i += 1u;
        j += 1u;
    }
}

/* ------------------------------------------------------------------ */
/* Scratch editing primitives                                          */
/* ------------------------------------------------------------------ */

/* Inserts n bytes from src at pos; false when the scratch is full. */
static bool emi_insert(char *scratch, size_t *len, size_t cap,
                       size_t pos, const char *src, size_t n)
{
    size_t k;

    if (pos > *len || n > cap || *len + n > cap) {
        return false;
    }
    for (k = *len; k > pos; --k) {
        scratch[k + n - 1u] = scratch[k - 1u];
    }
    for (k = 0u; k < n; ++k) {
        scratch[pos + k] = src[k];
    }
    *len += n;
    return true;
}

/* Replaces the span [pos, pos+old_len) with n bytes from src. */
static bool emi_replace_span(char *scratch, size_t *len, size_t cap,
                             size_t pos, size_t old_len,
                             const char *src, size_t n)
{
    size_t k;

    if (pos + old_len > *len || n > cap || *len + n < old_len ||
        *len - old_len + n > cap) {
        return false;
    }
    if (n >= old_len) {
        for (k = *len; k > pos + old_len; --k) {
            scratch[k + n - old_len - 1u] = scratch[k - 1u];
        }
    } else {
        for (k = pos + old_len; k < *len; ++k) {
            scratch[k + n - old_len] = scratch[k];
        }
    }
    for (k = 0u; k < n; ++k) {
        scratch[pos + k] = src[k];
    }
    *len = *len - old_len + n;
    return true;
}

/* ------------------------------------------------------------------ */
/* Transform core                                                      */
/* ------------------------------------------------------------------ */

/*
 * Transforms source (len bytes) into an arena-owned copy. The FIRST
 * operation is always a blank-line insertion, so the result is
 * byte-different whenever it exists. The final self-check
 * (emi_token_equal) guards against a generator bug: on mismatch the
 * call returns false and *out_len stays 0.
 */
bool emi_transform_source(const char *source, size_t len,
                          uint64_t seed, char **out_data,
                          size_t *out_len, void *arena);

bool emi_transform_source(const char *source, size_t len,
                          uint64_t seed, char **out_data,
                          size_t *out_len, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    EmiRng rng;
    EmiScan scan;
    char fill[8];
    char *scratch;
    size_t capacity;
    size_t used;
    size_t ops;
    size_t op;
    size_t i;

    if (source == NULL || out_data == NULL || out_len == NULL ||
        arena == NULL) {
        return false;
    }
    *out_data = NULL;
    *out_len = 0u;
    if (len == 0u) {
        return false;
    }
    capacity = len + EMI_SCRATCH_HEADROOM;
    scratch = (char *)sc_arena_alloc(ar, capacity, (size_t)1u);
    if (scratch == NULL) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        scratch[i] = source[i];
    }
    used = len;

    emi_rng_init(&rng, seed);

    /* Forced first edit: one blank line after the first newline
     * (guarantees byte-difference; a no-newline source falls back to
     * expanding the first safe span, and a source with neither is
     * rejected by the self-check). */
    emi_scan(scratch, used, &scan);
    if (scan.newline_count != 0u) {
        (void)emi_insert(scratch, &used, capacity,
                         scan.newline_offsets[0] + 1u, "\n", 1u);
    } else if (scan.span_count != 0u) {
        (void)emi_replace_span(scratch, &used, capacity,
                               scan.span_starts[0],
                               scan.span_lengths[0], "    ", 4u);
    }

    ops = 3u + (size_t)emi_below(&rng, 8u);
    for (op = 0u; op < ops; ++op) {
        uint64_t kind = emi_below(&rng, 5u);

        emi_scan(scratch, used, &scan);
        if (kind == 0u) {
            /* blank line after a newline */
            if (scan.newline_count != 0u) {
                size_t pick = (size_t)emi_below(
                    &rng, (uint64_t)scan.newline_count);

                (void)emi_insert(scratch, &used, capacity,
                                 scan.newline_offsets[pick] + 1u,
                                 "\n", 1u);
            }
        } else if (kind == 1u) {
            /* line comment just before a newline */
            static const char note[] = "/* emi note */";

            if (scan.newline_count != 0u) {
                size_t pick = (size_t)emi_below(
                    &rng, (uint64_t)scan.newline_count);

                (void)emi_insert(scratch, &used, capacity,
                                 scan.newline_offsets[pick], note,
                                 sizeof(note) - 1u);
            }
        } else if (kind == 2u) {
            /* block comment starting a fresh line */
            static const char block[] = "/* emi block */\n";

            if (scan.newline_count != 0u) {
                size_t pick = (size_t)emi_below(
                    &rng, (uint64_t)scan.newline_count);

                (void)emi_insert(scratch, &used, capacity,
                                 scan.newline_offsets[pick] + 1u,
                                 block, sizeof(block) - 1u);
            }
        } else if (kind == 3u) {
            /* whitespace reformat: collapse/expand/swap a safe span */
            if (scan.span_count != 0u) {
                size_t pick = (size_t)emi_below(
                    &rng, (uint64_t)scan.span_count);
                size_t new_len = 1u + (size_t)emi_below(&rng, 8u);
                bool use_tabs = emi_below(&rng, 2u) != 0u;

                for (i = 0u; i < new_len && i < sizeof(fill); ++i) {
                    fill[i] = use_tabs ? '\t' : ' ';
                }
                if (new_len > sizeof(fill)) {
                    new_len = sizeof(fill);
                }
                (void)emi_replace_span(
                    scratch, &used, capacity,
                    scan.span_starts[pick], scan.span_lengths[pick],
                    fill, new_len);
            }
        } else {
            /* backslash-newline splice inside a span of >= 2 bytes
             * that contains NO splice pair already (splitting an
             * existing pair would fabricate a stray backslash
             * token); at least one space stays on each side */
            size_t cand = 0u;
            size_t c;

            for (c = 0u; c < scan.span_count; ++c) {
                if (scan.span_lengths[c] >= 2u &&
                    !scan.span_spliced[c]) {
                    ++cand;
                }
            }
            if (cand != 0u) {
                size_t ticket = (size_t)emi_below(&rng,
                                                  (uint64_t)cand);
                size_t chosen = 0u;

                for (c = 0u; c < scan.span_count; ++c) {
                    if (scan.span_lengths[c] >= 2u &&
                        !scan.span_spliced[c]) {
                        if (ticket == 0u) {
                            chosen = c;
                            break;
                        }
                        --ticket;
                    }
                }
                (void)emi_replace_span(
                    scratch, &used, capacity,
                    scan.span_starts[chosen] +
                        scan.span_lengths[chosen] / 2u,
                    0u, "\\\n", 2u);
            }
        }
    }

    /* Self-check: the transform must be token-preserving. A failure
     * here is a generator defect (infrastructure class), never a
     * test verdict; nothing is written. */
    if (!emi_token_equal(source, len, scratch, used)) {
        return false;
    }
    *out_data = scratch;
    *out_len = used;
    return true;
}

/* ------------------------------------------------------------------ */
/* GeneratorOps                                                        */
/* ------------------------------------------------------------------ */

static const char emi_version[] = "emi 1.0 (spaceyC wave 4)";

static bool emi_initialize(Generator *generator)
{
    (void)generator;
    return true;
}

static bool emi_generate(Generator *generator, uint64_t seed,
                         const char *output_path)
{
    SC_Arena arena;
    SC_Buffer buffer;
    EmiRng rng;
    char *transformed;
    size_t transformed_len;
    const EmiCorpus *corpus;
    bool ok;

    (void)generator;
    if (output_path == NULL) {
        return false;
    }
    if (sc_arena_init(&arena, 32u * 1024u, 0u) != SC_OK) {
        return false;
    }
    if (sc_buffer_init(&buffer, &arena, 8u * 1024u) != SC_OK) {
        sc_arena_destroy(&arena);
        return false;
    }
    emi_rng_init(&rng, seed);
    corpus = &emi_corpora[emi_below(&rng, (uint64_t)EMI_CORPUS_COUNT)];

    ok = emi_transform_source(corpus->data, corpus->length, seed,
                              &transformed, &transformed_len, &arena);
    if (ok) {
        ok = sc_buffer_append(&buffer, transformed, transformed_len) ==
             SC_OK;
    }
    if (ok) {
        SC_Bytes bytes = sc_buffer_bytes(&buffer);

        ok = platform_write_file(output_path, bytes.data,
                                 bytes.length);
    }
    sc_arena_destroy(&arena);
    return ok;
}

static void emi_shutdown(Generator *generator)
{
    (void)generator;
}

/* Declared extern in testing/fuzz/generator.c (registry surface);
 * local prototypes satisfy -Wmissing-prototypes here. */
GeneratorInfo emi_generator_info(void);
const char *emi_test_corpus(size_t *len_out);

const GeneratorOps emi_generator_ops = {
    "emi",
    emi_version,
    emi_initialize,
    emi_generate,
    emi_shutdown,
    NULL
};

GeneratorInfo emi_generator_info(void)
{
    GeneratorInfo info;

    info.name = "emi";
    info.available = true;
    info.unavailable_reason = NULL;
    return info;
}

/* Corpus 0 for the self test (tests/unit/generator_test.c transforms
 * exactly these bytes and asserts token equality plus byte
 * difference). */
const char *emi_test_corpus(size_t *len_out)
{
    if (len_out != NULL) {
        *len_out = emi_corpora[0].length;
    }
    return emi_corpora[0].data;
}
