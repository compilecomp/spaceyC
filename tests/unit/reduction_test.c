/*
 * tests/unit/reduction_test.c — reduction layer self tests
 * (architecture section 13; result_store.h reduce_testcase contract;
 * wave 4, task W4-R).
 *
 * Style follows tests/scstd/arena_test.c: static case functions,
 * SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, one exported table at the
 * end (sc_reduction_test_table + count).
 *
 * The predicate driver is the file-content driver from
 * testing/reduction/predicates.c: every candidate is staged on disk
 * and loaded back, exactly like the real compile-based predicate will
 * stage sources, so the tests prove the reducer only emits bytes that
 * survive a full file round trip (including the empty candidate).
 *
 * No heap, no stdio: each test owns a small SC_Arena; scratch files
 * live under artifacts/selftest-reduce/.
 */

#include "test_harness.h"

#include "scstd/arena.h"

#include "testing/include/platform.h"
#include "testing/include/result_store.h"
#include "testing/reduction/reduction_internal.h"

#include <stddef.h>
#include <stdint.h>

#define REDUCE_DIR "artifacts/selftest-reduce"

/* Non-const needle storage: the predicate context is void*, and a
 * string literal is const-qualified (no const-discard casts). */
static char red_boom_needle[] = "BOOM";
#define REDUCE_INPUT REDUCE_DIR "/input.c"
#define REDUCE_OUTPUT REDUCE_DIR "/reduced.c"
#define REDUCE_STAGE REDUCE_DIR "/stage.tmp"

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static size_t red_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool red_bytes_equal(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

/*
 * Builds the 20-line corpus in the test arena: "line 00".."line 19"
 * with line index 7 replaced by "BOOM" (every line '\n'-terminated).
 * Returns the text and its length.
 */
static const char *red_make_corpus(SC_Arena *arena, size_t *length_out)
{
    static const char digits[] = "0123456789";
    char *text = (char *)sc_arena_alloc(arena, 200u, 1u);
    size_t used = 0u;

    for (size_t line = 0u; line < 20u; ++line) {
        if (line == 7u) {
            text[used++] = 'B';
            text[used++] = 'O';
            text[used++] = 'O';
            text[used++] = 'M';
        } else {
            text[used++] = 'l';
            text[used++] = 'i';
            text[used++] = 'n';
            text[used++] = 'e';
            text[used++] = ' ';
            text[used++] = digits[(line / 10u) % 10u];
            text[used++] = digits[line % 10u];
        }
        text[used++] = '\n';
    }
    *length_out = used;
    return text;
}

/* check(): true when some line equals the needle (context). */
static bool red_check_contains_line(const char *contents, size_t length,
                                   void *context)
{
    const char *needle = (const char *)context;
    size_t needle_len = red_cstr_len(needle);
    size_t i = 0u;

    if (contents == NULL && length != 0u) {
        return false;
    }
    while (i <= length) {
        size_t end = i;

        while (end < length && contents[end] != '\n') {
            ++end;
        }
        if (end - i == needle_len &&
            red_bytes_equal(&contents[i], needle, needle_len)) {
            return true;
        }
        if (end >= length) {
            break;
        }
        i = end + 1u;
    }
    return false;
}

/* check(): always false (nothing reproduces "the failure"). */
static bool red_check_never(const char *contents, size_t length,
                            void *context)
{
    (void)contents;
    (void)length;
    (void)context;
    return false;
}

/* check(): always true (the "failure" reproduces on any bytes). */
static bool red_check_always(const char *contents, size_t length,
                             void *context)
{
    (void)contents;
    (void)length;
    (void)context;
    return true;
}

/* Reads a file into the test arena (returns borrowed platform window
 * copied for safe keeping). NULL on I/O error. */
static const char *red_read_file(SC_Arena *arena, const char *path,
                                 size_t *length_out)
{
    char *data = NULL;
    size_t size = 0u;
    char *copy;

    if (!platform_read_file(path, &data, &size)) {
        return NULL;
    }
    copy = (char *)sc_arena_alloc(arena, size + 1u, 1u);
    if (copy == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < size; ++i) {
        copy[i] = data[i];
    }
    copy[size] = '\0';
    *length_out = size;
    return copy;
}

/* Wires the file-content driver for one check. */
static bool red_make_predicate(ReductionPredicate *predicate,
                               FileContentDriver *driver,
                               bool (*check)(const char *contents,
                                             size_t length,
                                             void *context),
                               void *context)
{
    return file_content_predicate_init(predicate, driver, REDUCE_STAGE,
                                       check, context);
}

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

/*
 * The core contract: a 20-line file whose predicate is "contains the
 * line BOOM" reduces to exactly that line. Delta debugging removes
 * the other 19 lines, then the character pass deletes the trailing
 * newline (the predicate still holds for "BOOM"), so the best
 * candidate is the 4 bytes "BOOM" — the line, minimized. The input
 * file must stay byte-identical, and the reduction log must exist
 * and be non-empty.
 */
static void reduce_boom_line_minimizes(void)
{
    SC_Arena arena;
    const char *corpus;
    size_t corpus_len;
    const char *before;
    size_t before_len;
    ReductionPredicate predicate;
    FileContentDriver driver;
    const char *output;
    size_t output_len;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));

    corpus = red_make_corpus(&arena, &corpus_len);
    SC_TEST_ASSERT(platform_write_file(REDUCE_INPUT, corpus,
                                       corpus_len));

    /* Snapshot the input bytes BEFORE the reduction. */
    before = red_read_file(&arena, REDUCE_INPUT, &before_len);
    SC_TEST_ASSERT(before != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)before_len, (uint64_t)corpus_len);

    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_contains_line,
                                      red_boom_needle));
    SC_TEST_ASSERT(reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                   &predicate, 8u));

    /* Exactly the BOOM line survives (newline deleted by the
     * character pass; the predicate defines reproduction). */
    output = red_read_file(&arena, REDUCE_OUTPUT, &output_len);
    SC_TEST_ASSERT(output != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)output_len, 4u);
    SC_TEST_ASSERT(red_bytes_equal(output, "BOOM", 4u));

    /* The input file is NEVER modified. */
    {
        const char *after;
        size_t after_len;

        after = red_read_file(&arena, REDUCE_INPUT, &after_len);
        SC_TEST_ASSERT(after != NULL);
        SC_TEST_ASSERT_EQ_U64((uint64_t)after_len,
                              (uint64_t)before_len);
        SC_TEST_ASSERT(red_bytes_equal(after, before, before_len));
    }

    /* The reduction log exists and records the work. */
    SC_TEST_ASSERT(platform_path_exists(REDUCE_OUTPUT ".log"));
    {
        uint64_t log_size = 0u;

        SC_TEST_ASSERT(platform_file_size(REDUCE_OUTPUT ".log",
                                          &log_size));
        SC_TEST_ASSERT(log_size > 0u);
    }

    sc_arena_destroy(&arena);
}

/*
 * max_passes = 0 selects the documented default (32): the same
 * reduction must succeed without an explicit bound.
 */
static void reduce_max_passes_zero_default(void)
{
    SC_Arena arena;
    const char *corpus;
    size_t corpus_len;
    ReductionPredicate predicate;
    FileContentDriver driver;
    const char *output;
    size_t output_len;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));

    corpus = red_make_corpus(&arena, &corpus_len);
    SC_TEST_ASSERT(platform_write_file(REDUCE_INPUT, corpus,
                                       corpus_len));

    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_contains_line,
                                      red_boom_needle));
    SC_TEST_ASSERT(reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                   &predicate, 0u));

    output = red_read_file(&arena, REDUCE_OUTPUT, &output_len);
    SC_TEST_ASSERT(output != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)output_len, 4u);
    SC_TEST_ASSERT(red_bytes_equal(output, "BOOM", 4u));

    sc_arena_destroy(&arena);
}

/*
 * A predicate that always rejects accepts no reduction: the call
 * returns false and output_path holds a byte copy of the original
 * (the contract's "nothing reduced" path).
 */
static void reduce_rejecting_predicate_copies_input(void)
{
    SC_Arena arena;
    const char *corpus;
    size_t corpus_len;
    ReductionPredicate predicate;
    FileContentDriver driver;
    const char *output;
    size_t output_len;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));

    corpus = red_make_corpus(&arena, &corpus_len);
    SC_TEST_ASSERT(platform_write_file(REDUCE_INPUT, corpus,
                                       corpus_len));

    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_never, NULL));
    SC_TEST_ASSERT(!reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                    &predicate, 8u));

    output = red_read_file(&arena, REDUCE_OUTPUT, &output_len);
    SC_TEST_ASSERT(output != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)output_len, (uint64_t)corpus_len);
    SC_TEST_ASSERT(red_bytes_equal(output, corpus, corpus_len));

    /* The input is untouched here too. */
    {
        const char *after;
        size_t after_len;

        after = red_read_file(&arena, REDUCE_INPUT, &after_len);
        SC_TEST_ASSERT(after != NULL);
        SC_TEST_ASSERT_EQ_U64((uint64_t)after_len, (uint64_t)corpus_len);
        SC_TEST_ASSERT(red_bytes_equal(after, corpus, corpus_len));
    }

    sc_arena_destroy(&arena);
}

/*
 * A predicate that accepts everything drives the candidate to the
 * empty file: the empty candidate (length 0) must survive the whole
 * staging round trip (write + read + check).
 */
static void reduce_accepting_predicate_empties(void)
{
    SC_Arena arena;
    const char *corpus;
    size_t corpus_len;
    ReductionPredicate predicate;
    FileContentDriver driver;
    const char *output;
    size_t output_len;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));

    corpus = red_make_corpus(&arena, &corpus_len);
    SC_TEST_ASSERT(platform_write_file(REDUCE_INPUT, corpus,
                                       corpus_len));

    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_always, NULL));
    SC_TEST_ASSERT(reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                   &predicate, 0u));

    output = red_read_file(&arena, REDUCE_OUTPUT, &output_len);
    SC_TEST_ASSERT(output != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)output_len, 0u);

    sc_arena_destroy(&arena);
}

/*
 * A missing input file is an I/O error: false, no output written.
 * Invalid arguments (NULL predicate) are refused the same way.
 */
static void reduce_missing_input_and_bad_args(void)
{
    SC_Arena arena;
    ReductionPredicate predicate;
    FileContentDriver driver;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));

    SC_TEST_ASSERT(!reduce_testcase(REDUCE_DIR "/no-such-input.c",
                                    REDUCE_OUTPUT, &predicate, 8u));

    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_always, NULL));
    SC_TEST_ASSERT(!reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT, NULL,
                                    8u));
    predicate.accept = NULL;
    SC_TEST_ASSERT(!reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                    &predicate, 8u));
    SC_TEST_ASSERT(!reduce_testcase(NULL, REDUCE_OUTPUT, &predicate,
                                    8u));
    SC_TEST_ASSERT(!reduce_testcase(REDUCE_INPUT, NULL, &predicate,
                                    8u));

    sc_arena_destroy(&arena);
}

/*
 * The log grows by APPEND (the contract says "appends to
 * output_path + .log"), so a second reduction of the same output
 * path leaves the previous entries in place and still non-empty.
 */
static void reduce_log_appends_across_runs(void)
{
    SC_Arena arena;
    uint64_t size_first = 0u;
    uint64_t size_second = 0u;
    ReductionPredicate predicate;
    FileContentDriver driver;
    const char *corpus;
    size_t corpus_len;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive(REDUCE_DIR));
    SC_TEST_ASSERT(platform_remove_tree(REDUCE_OUTPUT ".log"));

    corpus = red_make_corpus(&arena, &corpus_len);
    SC_TEST_ASSERT(platform_write_file(REDUCE_INPUT, corpus,
                                       corpus_len));
    SC_TEST_ASSERT(red_make_predicate(&predicate, &driver,
                                      red_check_contains_line,
                                      red_boom_needle));

    SC_TEST_ASSERT(reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                   &predicate, 8u));
    SC_TEST_ASSERT(platform_file_size(REDUCE_OUTPUT ".log",
                                      &size_first));
    SC_TEST_ASSERT(size_first > 0u);

    /* Second run: same output path, log keeps growing. */
    SC_TEST_ASSERT(reduce_testcase(REDUCE_INPUT, REDUCE_OUTPUT,
                                   &predicate, 8u));
    SC_TEST_ASSERT(platform_file_size(REDUCE_OUTPUT ".log",
                                      &size_second));
    SC_TEST_ASSERT(size_second > size_first);

    sc_arena_destroy(&arena);
}

const SC_Test sc_reduction_test_table[] = {
    { "reduce/boom_line_minimizes", reduce_boom_line_minimizes },
    { "reduce/max_passes_zero_default", reduce_max_passes_zero_default },
    { "reduce/rejecting_predicate_copies_input",
      reduce_rejecting_predicate_copies_input },
    { "reduce/accepting_predicate_empties",
      reduce_accepting_predicate_empties },
    { "reduce/missing_input_and_bad_args",
      reduce_missing_input_and_bad_args },
    { "reduce/log_appends_across_runs", reduce_log_appends_across_runs },
};

const size_t sc_reduction_test_table_count =
    sizeof(sc_reduction_test_table) / sizeof(sc_reduction_test_table[0]);
