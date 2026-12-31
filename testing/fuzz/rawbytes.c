/*
 * testing/fuzz/rawbytes.c — robustness generator
 * (c23-compiler-testing-architecture.md section 12; wave 4, task
 * W4-T2).
 *
 * NO VALIDITY IS CLAIMED for any output. The contract is the
 * robustness invariant only: whatever bytes this generator writes,
 * the candidate must terminate with exit 0, 1, or 2 (a diagnostic)
 * within the job timeout — never a signal, a sanitizer report, or a
 * hang. The harness classifies those as crashes; the generator's job
 * is to make them likely to be FOUND.
 *
 * Three modes, cycled by the seed through generator_mix64:
 *
 *   mode 0  byte soup        0..64 KiB of pseudo-random bytes,
 *                            ASCII-printable weighted, with explicit
 *                            0x00 / 0xFF / high-byte population and
 *                            backslash-newline runs (splice handling
 *                            is translation phase 2 and a classic
 *                            crash source).
 *
 *   mode 1  structured      one of six embedded seed corpora
 *            mutation        (realistic preprocessing/declaration
 *                            sources, 200-800 bytes each) mutated by
 *                            byte flips, chunk delete, chunk
 *                            duplicate, and bracket/quote insertion
 *                            at seeded offsets — near-valid inputs
 *                            that walk the error paths instead of
 *                            the first-token reject path.
 *
 *   mode 2  token splice     the same corpora with pp fragments
 *                            ("#define X(", "static_assert(", "0b",
 *                            "''", "'\\'", "u8\"", ...) inserted at
 *                            seeded offsets, aiming at the lexer's
 *                            pp-number, literal, and directive
 *                            scanners.
 *
 * DETERMINISM: the mode selection, every size, offset, and byte
 * derive from the seed through generator_mix64 alone (same rng chain
 * as custom23). Same seed, byte-identical file.
 *
 * No heap, no stdio: mode 0 streams into an SC_Buffer; modes 1/2
 * mutate an arena scratch copy and append the result to an SC_Buffer;
 * the file is written with platform_write_file. No OS headers;
 * <string.h> is not included (-Iscstd shadows it), byte helpers are
 * local.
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

static size_t raw_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

/* ------------------------------------------------------------------ */
/* Seeded stream (generator_mix64 only; same chain as custom23.c)      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t state;
} RawRng;

static void raw_rng_init(RawRng *rng, uint64_t seed)
{
    rng->state = generator_mix64(seed);
}

static uint64_t raw_rng_next(RawRng *rng)
{
    rng->state = generator_mix64(rng->state ^ 0x9e3779b97f4a7c15ULL);
    return rng->state;
}

/* Uniform draw below `bound` (bound >= 1), rejection sampled. */
static uint64_t raw_below(RawRng *rng, uint64_t bound)
{
    uint64_t limit;
    uint64_t draw;

    if (bound <= 1u) {
        return 0u;
    }
    limit = UINT64_MAX - (UINT64_MAX % bound);
    for (;;) {
        draw = raw_rng_next(rng);
        if (draw < limit) {
            return draw % bound;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Embedded seed corpora (authored; realistic, 200-800 bytes)          */
/* ------------------------------------------------------------------ */

static const char RAW_CORPUS_MACROS[] =
    "#define LIMIT 64\n"
    "#define WIDE(x) x\n"
    "#define JOIN(a, b) a ## b\n"
    "#define TEXT(x) # x\n"
    "int joined[JOIN(LIMIT, 2)];\n"
    "static_assert(1, TEXT(LIMIT is fine));\n"
    "#if LIMIT > 32\n"
    "int big_enough;\n"
    "#elif LIMIT > 16\n"
    "int medium;\n"
    "#else\n"
    "int small;\n"
    "#endif\n"
    "#undef WIDE\n"
    "#define WIDE(x) W x\n"
    "int after_redefine;\n";

static const char RAW_CORPUS_TYPES[] =
    "typedef unsigned long ulong_t;\n"
    "typedef int *int_ptr;\n"
    "ulong_t counter;\n"
    "int_ptr table[32];\n"
    "const ulong_t *readonly_view;\n"
    "volatile int flags;\n"
    "int * restrict only_path;\n"
    "ulong_t *const *const table_of_views;\n"
    "char buffer[0x100];\n"
    "double samples[1'024];\n"
    "int bits[0b1010];\n";

static const char RAW_CORPUS_FUNCTIONS[] =
    "int apply(int value, int (*op)(int));\n"
    "void log_message(const char *text);\n"
    "double compute(int, double, long);\n"
    "int (*step)(int);\n"
    "int (*pipeline[8])(int);\n"
    "void noop(void);\n"
    "int identity(int x);\n"
    "long reduce(int count, int *values);\n";

static const char RAW_CORPUS_ASSERTS[] =
    "static_assert(1);\n"
    "static_assert('q');\n"
    "static_assert(42, \"the answer\");\n"
    "struct node;\n"
    "union value;\n"
    "struct node *head;\n"
    "union value *current;\n"
    "static_assert(7, \"lucky\");\n"
    "enum status;\n";

static const char RAW_CORPUS_SPLICES[] =
    "#define MESSAGE \"hello \\\n world\"\n"
    "const char *text;\n"
    "static_assert(1, \"spliced \\\n message\");\n"
    "#def\\\nine SPLICED 5\n"
    "int spliced_array[SPLICED];\n"
    "#\\\n\nint after_null;\n"
    "int trailing;\n";

static const char RAW_CORPUS_STORAGE[] =
    "extern int shared_counter;\n"
    "static int module_local;\n"
    "extern double shared_table[16];\n"
    "static const int constants[4];\n"
    "int first, second, *third, fourth[8];\n"
    "static long another, *pointer_to_long;\n"
    "extern char name_buffer[64];\n"
    "int (nested), *also_nested, (*function_style)(int);\n";

typedef struct {
    const char *data;
    size_t length;
} RawCorpus;

static const RawCorpus raw_corpora[] = {
    { RAW_CORPUS_MACROS, sizeof(RAW_CORPUS_MACROS) - 1u },
    { RAW_CORPUS_TYPES, sizeof(RAW_CORPUS_TYPES) - 1u },
    { RAW_CORPUS_FUNCTIONS, sizeof(RAW_CORPUS_FUNCTIONS) - 1u },
    { RAW_CORPUS_ASSERTS, sizeof(RAW_CORPUS_ASSERTS) - 1u },
    { RAW_CORPUS_SPLICES, sizeof(RAW_CORPUS_SPLICES) - 1u },
    { RAW_CORPUS_STORAGE, sizeof(RAW_CORPUS_STORAGE) - 1u }
};

#define RAW_CORPUS_COUNT \
    (sizeof(raw_corpora) / sizeof(raw_corpora[0]))

/* Mutation scratch headroom: bounded insertions can never exceed
 * this above the source length (documented campaign bound). */
#define RAW_SCRATCH_HEADROOM ((size_t)4096u)

/* ------------------------------------------------------------------ */
/* Mode 0: byte soup                                                   */
/* ------------------------------------------------------------------ */

static bool raw_mode_soup(RawRng *rng, SC_Buffer *out)
{
    size_t size = (size_t)raw_below(rng, 64u * 1024u + 1u);
    size_t i;

    for (i = 0u; i < size; ++i) {
        uint64_t class_pick = raw_below(rng, 100u);
        uint8_t byte;

        if (class_pick < 65u) {
            /* ASCII printable bulk */
            byte = (uint8_t)(32u + raw_below(rng, 95u));
        } else if (class_pick < 75u) {
            /* whitespace population */
            static const uint8_t ws[] = {
                ' ', '\t', '\n', '\r', '\v', '\f'
            };

            byte = ws[raw_below(rng, (uint64_t)sizeof(ws))];
        } else if (class_pick < 80u) {
            byte = 0x00u;
        } else if (class_pick < 85u) {
            byte = 0xffu;
        } else if (class_pick < 90u) {
            /* high bytes (UTF-8-ish and beyond) */
            byte = (uint8_t)(0x80u + raw_below(rng, 0x80u));
        } else if (class_pick < 95u) {
            byte = (uint8_t)'\\';
        } else {
            /* backslash-newline runs: splice handling under fire */
            static const char run[] = "\\\n";
            size_t reps = 1u + (size_t)raw_below(rng, 4u);
            size_t r;

            for (r = 0u; r < reps && i < size; ++r) {
                if (sc_buffer_append(out, run, 2u) != SC_OK) {
                    return false;
                }
                i += 2u;
            }
            if (i < size) {
                /* one plain byte after the run */
                if (sc_buffer_append_byte(
                        out, (uint8_t)(32u + raw_below(rng, 95u))) !=
                    SC_OK) {
                    return false;
                }
                ++i;
            }
            continue;
        }
        if (sc_buffer_append_byte(out, byte) != SC_OK) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Modes 1/2: corpus copy + in-place mutation helpers                  */
/* ------------------------------------------------------------------ */

/* Copies the chosen corpus into a scratch allocation. The arena is
 * the caller's; scratch capacity is corpus + headroom. */
static char *raw_scratch_copy(SC_Arena *arena, RawRng *rng,
                              size_t *len_out, size_t *cap_out)
{
    const RawCorpus *corpus =
        &raw_corpora[raw_below(rng, (uint64_t)RAW_CORPUS_COUNT)];
    size_t length = corpus->length;
    size_t capacity = length + RAW_SCRATCH_HEADROOM;
    char *scratch = (char *)sc_arena_alloc(arena, capacity, (size_t)1u);
    size_t i;

    if (scratch == NULL) {
        return NULL;
    }
    for (i = 0u; i < length; ++i) {
        scratch[i] = corpus->data[i];
    }
    *len_out = length;
    *cap_out = capacity;
    return scratch;
}

/* Inserts one byte at position, shifting the tail right. Returns
 * false when the scratch is full. */
static bool raw_insert_byte(char *scratch, size_t *len, size_t cap,
                            size_t pos, char byte)
{
    size_t i;

    if (pos > *len || *len + 1u >= cap) {
        return false;
    }
    for (i = *len; i > pos; --i) {
        scratch[i] = scratch[i - 1u];
    }
    scratch[pos] = byte;
    *len += 1u;
    return true;
}

/* Deletes `count` bytes at position (bounded to the tail). */
static void raw_delete(char *scratch, size_t *len, size_t pos,
                       size_t count)
{
    size_t i;

    if (pos >= *len) {
        return;
    }
    if (count > *len - pos) {
        count = *len - pos;
    }
    for (i = pos; i + count < *len; ++i) {
        scratch[i] = scratch[i + count];
    }
    *len -= count;
}

/* ------------------------------------------------------------------ */
/* Mode 1: structured mutation                                         */
/* ------------------------------------------------------------------ */

static bool raw_mode_mutate(SC_Arena *arena, RawRng *rng,
                           SC_Buffer *out)
{
    size_t len;
    size_t cap;
    char *scratch = raw_scratch_copy(arena, rng, &len, &cap);
    size_t mutations = 2u + (size_t)raw_below(rng, 8u);
    size_t m;

    if (scratch == NULL) {
        return false;
    }
    for (m = 0u; m < mutations; ++m) {
        uint64_t kind = raw_below(rng, 4u);

        if (kind == 0u) {
            /* byte flip anywhere */
            size_t pos = (size_t)raw_below(rng, (uint64_t)len);

            scratch[pos] =
                (char)(uint8_t)raw_below(rng, 256u);
        } else if (kind == 1u) {
            /* chunk delete */
            size_t pos = (size_t)raw_below(rng, (uint64_t)len);
            size_t count = 1u + (size_t)raw_below(rng, 16u);

            raw_delete(scratch, &len, pos, count);
        } else if (kind == 2u) {
            /* chunk duplicate: copy a bounded run to a seeded
             * offset (capacity-bounded insert loop) */
            size_t src = (size_t)raw_below(rng, (uint64_t)len);
            size_t count = 1u + (size_t)raw_below(rng, 16u);
            size_t dst = (size_t)raw_below(rng, (uint64_t)len);
            size_t i;

            if (count > len - src) {
                count = len - src;
            }
            for (i = 0u; i < count; ++i) {
                if (!raw_insert_byte(scratch, &len, cap, dst + i,
                                     scratch[src + i])) {
                    break; /* scratch full: keep what fits */
                }
            }
        } else {
            /* bracket or quote insertion at a seeded offset */
            static const char brackets[] = { '(', ')', '[', ']',
                                             '{', '}', '"', '\'' };
            size_t pos = (size_t)raw_below(rng, (uint64_t)len + 1u);

            (void)raw_insert_byte(
                scratch, &len, cap, pos,
                brackets[raw_below(
                    rng, (uint64_t)sizeof(brackets))]);
        }
    }
    return sc_buffer_append(out, scratch, len) == SC_OK;
}

/* ------------------------------------------------------------------ */
/* Mode 2: token splice                                                */
/* ------------------------------------------------------------------ */

static const char *const raw_splice_fragments[] = {
    "#define X(",
    "static_assert(",
    "0b",
    "''",
    "'\\'",
    "u8\"",
    "#include \"",
    "#if 0",
    "#endif",
    "##",
    "#",
    "\\\n",
    "1'0",
    "0x",
    "\"unterminated",
    "'c'"
};

#define RAW_FRAGMENT_COUNT \
    (sizeof(raw_splice_fragments) / sizeof(raw_splice_fragments[0]))

static bool raw_mode_splice(SC_Arena *arena, RawRng *rng,
                            SC_Buffer *out)
{
    size_t len;
    size_t cap;
    char *scratch = raw_scratch_copy(arena, rng, &len, &cap);
    size_t insertions = 1u + (size_t)raw_below(rng, 6u);
    size_t n;

    if (scratch == NULL) {
        return false;
    }
    for (n = 0u; n < insertions; ++n) {
        const char *fragment =
            raw_splice_fragments[raw_below(
                rng, (uint64_t)RAW_FRAGMENT_COUNT)];
        size_t frag_len = raw_cstr_len(fragment);
        size_t pos = (size_t)raw_below(rng, (uint64_t)len + 1u);
        size_t i;

        for (i = 0u; i < frag_len; ++i) {
            if (!raw_insert_byte(scratch, &len, cap, pos + i,
                                 fragment[i])) {
                break; /* scratch full: keep what fits */
            }
        }
    }
    return sc_buffer_append(out, scratch, len) == SC_OK;
}

/* ------------------------------------------------------------------ */
/* GeneratorOps                                                        */
/* ------------------------------------------------------------------ */

static const char raw_version[] = "rawbytes 1.0 (spaceyC wave 4)";

static bool rawbytes_initialize(Generator *generator)
{
    (void)generator; /* in-tree generator: no external tool state */
    return true;
}

static bool rawbytes_generate(Generator *generator, uint64_t seed,
                              const char *output_path)
{
    SC_Arena arena;
    SC_Buffer buffer;
    RawRng rng;
    SC_Bytes bytes;
    uint64_t mode;
    bool ok;

    (void)generator;
    if (output_path == NULL) {
        return false;
    }
    if (sc_arena_init(&arena, 128u * 1024u, 0u) != SC_OK) {
        return false;
    }
    if (sc_buffer_init(&buffer, &arena, 16u * 1024u) != SC_OK) {
        sc_arena_destroy(&arena);
        return false;
    }
    raw_rng_init(&rng, seed);
    mode = raw_below(&rng, 3u);

    if (mode == 0u) {
        ok = raw_mode_soup(&rng, &buffer);
    } else if (mode == 1u) {
        ok = raw_mode_mutate(&arena, &rng, &buffer);
    } else {
        ok = raw_mode_splice(&arena, &rng, &buffer);
    }

    if (!ok) {
        sc_arena_destroy(&arena);
        return false;
    }
    bytes = sc_buffer_bytes(&buffer);
    ok = platform_write_file(output_path, bytes.data, bytes.length);
    sc_arena_destroy(&arena);
    return ok;
}

static void rawbytes_shutdown(Generator *generator)
{
    (void)generator;
}

/* Declared extern in testing/fuzz/generator.c (the registry owns the
 * public surface); the local prototype satisfies -Wmissing-prototypes
 * in this translation unit. */
GeneratorInfo rawbytes_generator_info(void);

const GeneratorOps rawbytes_generator_ops = {
    "rawbytes",
    raw_version,
    rawbytes_initialize,
    rawbytes_generate,
    rawbytes_shutdown,
    NULL
};

GeneratorInfo rawbytes_generator_info(void)
{
    GeneratorInfo info;

    info.name = "rawbytes";
    info.available = true;
    info.unavailable_reason = NULL;
    return info;
}
