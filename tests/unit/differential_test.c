/*
 * tests/unit/differential_test.c — differential layer self tests
 * (architecture sections 11 and 13; wave 4, task W4-R).
 *
 * Style follows tests/scstd/arena_test.c: static case functions,
 * SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, one exported table at the
 * end (sc_differential_test_table + count).
 *
 * Coverage: the ct_normalize_tokens battery (linemarker dropping,
 * whitespace collapsing, token preservation), all three ctest.h
 * diff_* comparisons, every oracle_resolve_status decision row
 * (including the xfail halves), and every classify_outcome class row
 * of the architecture section 13 table as implemented by oracle.c.
 *
 * No heap, no stdio: each test owns a small SC_Arena.
 */

#include "test_harness.h"

#include "scstd/arena.h"
#include "scstd/base.h"
#include "scstd/buffer.h"

#include "testing/differential/oracle.h"
#include "testing/include/ctest.h"
#include "testing/include/test_types.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static size_t diff_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool diff_bytes_equal(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

/*
 * Flattens a (possibly multi-chunk) SC_Buffer into one arena block
 * (one extra byte for the NUL); sc_buffer_bytes documents a
 * first-chunk-only view, so tests walk the chain. Returns NULL on
 * arena exhaustion.
 */
static const char *diff_flatten(const SC_Buffer *buffer, SC_Arena *arena)
{
    size_t total = buffer->length;
    char *flat = (char *)sc_arena_alloc(
        arena, total + 1u, 1u);
    const SC_BufferChunk *chunk = buffer->first;
    size_t done = 0u;

    if (flat == NULL) {
        return NULL;
    }
    while (chunk != NULL) {
        for (size_t i = 0u; i < chunk->used; ++i) {
            flat[done++] = (char)chunk->data[i];
        }
        chunk = chunk->next;
    }
    flat[total] = '\0';
    return flat;
}

/* Normalizes `text` into a fresh buffer owned by arena. */
static bool diff_normalize_text(const char *text, SC_Arena *arena,
                                SC_Buffer *buffer)
{
    if (sc_buffer_init(buffer, arena, 0u) != SC_OK) {
        return false;
    }
    return ct_normalize_tokens(text, diff_cstr_len(text), buffer);
}

/* Asserts that normalizing `text` yields exactly `expected`. */
static bool diff_expect_normalized(SC_Arena *arena, const char *text,
                                   const char *expected)
{
    SC_Buffer buffer;

    if (!diff_normalize_text(text, arena, &buffer)) {
        return false;
    }
    {
        const char *flat = diff_flatten(&buffer, arena);
        size_t expected_len = diff_cstr_len(expected);

        return flat != NULL && buffer.length == expected_len &&
               diff_bytes_equal(flat, expected, expected_len);
    }
}

/* ------------------------------------------------------------------ */
/* ct_normalize_tokens battery                                         */
/* ------------------------------------------------------------------ */

static void normalize_drops_linemarkers(void)
{
    SC_Arena arena;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);

    /* GCC-shaped linemarkers (including `# 0`, flag suffixes, and
     * <built-in> pseudo files) vanish whole; content stays. */
    SC_TEST_ASSERT(diff_expect_normalized(
        &arena,
        "# 1 \"f.c\"\nint x;\n# 2 \"f.c\" 2\nint y;\n# 0 \"<built-in>\"\n",
        "int\nx\n;\nint\ny\n;\n"));
    SC_TEST_ASSERT(diff_expect_normalized(
        &arena, "# 0 \"a.c\"\n# 1 \"b.h\" 1 3 4\n", ""));
    /* The rule is mechanical: '#', ' ', DIGIT. "# 1x" still matches
     * (the digit is what matters), "# x1" does not. */
    SC_TEST_ASSERT(diff_expect_normalized(&arena,
                                          "# 1x dropped anyway\nz\n",
                                          "z\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena,
                                          "# x1 stays\nz\n",
                                          "#\nx1\nstays\nz\n"));
    /* '#pragma'/'#line' style directives have no '# ' prefix. */
    SC_TEST_ASSERT(diff_expect_normalized(&arena,
                                          "#pragma once\nx\n",
                                          "#\npragma\nonce\nx\n"));

    sc_arena_destroy(&arena);
}

static void normalize_collapses_whitespace(void)
{
    SC_Arena arena;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);

    /*
     * Whitespace separates tokens and is dropped; the canonical form
     * is one token per line (token bytes then '\n'), so adjacency
     * differences ("( *" vs "(*") compare equal and a missing final
     * newline cannot fabricate a mismatch (wave 4 tokenizer).
     */
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "int\tx  \r\n y;\n",
                                          "int\nx\ny\n;\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "a\n\n\nb", "a\nb\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "a \t + \t b", "a\n+\nb\n"));
    /* Token boundaries are REAL boundaries: "+ +" and "++" stay
     * different tokens (a whitespace strip would merge them). */
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "a + + b",
                                          "a\n+\n+\nb\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "a ++ b", "a\n++\nb\n"));
    /* C23 digit separators keep a pp-number ONE token (wave 4 fuzz
     * finding: 1'506 split and the differential flagged it). */
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "int a[1'506];",
                                          "int\na\n[\n1'506\n]\n;\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "  \n\t int x; \n\n",
                                          "int\nx\n;\n"));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "", ""));
    SC_TEST_ASSERT(diff_expect_normalized(&arena, "\n \n", ""));

    sc_arena_destroy(&arena);
}

static void normalize_preserves_token_difference(void)
{
    SC_Arena arena;
    SC_Buffer a;
    SC_Buffer b;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);

    /* Non-whitespace bytes survive verbatim: token changes stay
     * visible after normalization. */
    SC_TEST_ASSERT(diff_normalize_text("int x;", &arena, &a));
    SC_TEST_ASSERT(diff_normalize_text("int y;", &arena, &b));
    SC_TEST_ASSERT(a.length == b.length);
    SC_TEST_ASSERT(!diff_bytes_equal(diff_flatten(&a, &arena),
                                     diff_flatten(&b, &arena),
                                     a.length));

    SC_TEST_ASSERT(diff_normalize_text("int x;", &arena, &a));
    SC_TEST_ASSERT(diff_normalize_text("int x; int y;", &arena, &b));
    SC_TEST_ASSERT(b.length > a.length); /* token count differs */

    /* Null with nonzero length is invalid. Null with zero length is
     * the empty token stream APPENDED to a fresh buffer (the helper
     * appends; it never resets `out`). */
    SC_TEST_ASSERT(!ct_normalize_tokens(NULL, 5u, &a));
    {
        SC_Buffer empty;

        SC_TEST_ASSERT_EQ_U64((uint64_t)sc_buffer_init(&empty, &arena,
                                                       0u),
                              (uint64_t)SC_OK);
        SC_TEST_ASSERT(ct_normalize_tokens(NULL, 0u, &empty));
        SC_TEST_ASSERT_EQ_U64((uint64_t)empty.length, 0u);
    }

    sc_arena_destroy(&arena);
}

/* ------------------------------------------------------------------ */
/* diff_compare_preprocessed                                           */
/* ------------------------------------------------------------------ */

static void compare_preprocessed_match_cases(void)
{
    DiffInputs inputs;

    /* Identical bytes. */
    inputs.candidate_output = "int x;\nint y;\n";
    inputs.candidate_size = diff_cstr_len(inputs.candidate_output);
    inputs.reference_output = "int x;\nint y;\n";
    inputs.reference_size = inputs.candidate_size;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MATCH);

    /* Linemarker-only difference: the reference (gcc) emits `# n
     * "file"` lines; the candidate does not. */
    inputs.candidate_output = "int x;\n";
    inputs.candidate_size = diff_cstr_len(inputs.candidate_output);
    inputs.reference_output =
        "# 1 \"f.c\"\nint x;\n# 2 \"f.c\" 2\n";
    inputs.reference_size = diff_cstr_len(inputs.reference_output);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MATCH);

    /* Whitespace-only difference, including the missing tail
     * newline and CRLF line endings. */
    inputs.candidate_output = "int x;";
    inputs.candidate_size = diff_cstr_len(inputs.candidate_output);
    inputs.reference_output = "int  x;\r\n\n";
    inputs.reference_size = diff_cstr_len(inputs.reference_output);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MATCH);

    /* Empty against linemarker-only. */
    inputs.candidate_output = "";
    inputs.candidate_size = 0u;
    inputs.reference_output = "# 0 \"a\"\n# 1 \"b\" 3 4\n";
    inputs.reference_size = diff_cstr_len(inputs.reference_output);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MATCH);
}

static void compare_preprocessed_mismatch_cases(void)
{
    DiffInputs inputs;

    /* A token changed: evidence, returned as MISMATCH (never a
     * failure decision — that is oracle_resolve_status's job). */
    inputs.candidate_output = "int x;\n";
    inputs.candidate_size = diff_cstr_len(inputs.candidate_output);
    inputs.reference_output = "int y;\n";
    inputs.reference_size = diff_cstr_len(inputs.reference_output);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MISMATCH);

    /* Token count differs. */
    inputs.candidate_output = "int x;";
    inputs.candidate_size = diff_cstr_len(inputs.candidate_output);
    inputs.reference_output = "int x; int y;";
    inputs.reference_size = diff_cstr_len(inputs.reference_output);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_MISMATCH);

    /* Malformed inputs are inconclusive, not mismatched. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(NULL),
        (uint64_t)ORACLE_INCONCLUSIVE);
    inputs.candidate_output = NULL;
    inputs.candidate_size = 4u;
    inputs.reference_output = "int x;";
    inputs.reference_size = 6u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)diff_compare_preprocessed(&inputs),
        (uint64_t)ORACLE_INCONCLUSIVE);
}

/* ------------------------------------------------------------------ */
/* diff_compare_exit_codes / diff_compare_stdout                       */
/* ------------------------------------------------------------------ */

static void compare_exit_codes(void)
{
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(0, 0),
                          (uint64_t)ORACLE_MATCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(1, 1),
                          (uint64_t)ORACLE_MATCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(2, 2),
                          (uint64_t)ORACLE_MATCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(0, 1),
                          (uint64_t)ORACLE_MISMATCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(1, 0),
                          (uint64_t)ORACLE_MISMATCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_exit_codes(0, -1),
                          (uint64_t)ORACLE_MISMATCH);
}

static void compare_stdout_exact_bytes(void)
{
    DiffInputs inputs;

    /* Exact byte comparison: no normalization on program stdout. */
    inputs.candidate_output = "hello\n";
    inputs.candidate_size = 6u;
    inputs.reference_output = "hello\n";
    inputs.reference_size = 6u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_stdout(&inputs),
                          (uint64_t)ORACLE_MATCH);

    /* Same size, different bytes. */
    inputs.reference_output = "howdy\n";
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_stdout(&inputs),
                          (uint64_t)ORACLE_MISMATCH);

    /* Different sizes (even with equal prefixes). */
    inputs.candidate_output = "hello";
    inputs.candidate_size = 5u;
    inputs.reference_output = "hello\n";
    inputs.reference_size = 6u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_stdout(&inputs),
                          (uint64_t)ORACLE_MISMATCH);

    /* Both empty. */
    inputs.candidate_output = "";
    inputs.candidate_size = 0u;
    inputs.reference_output = "";
    inputs.reference_size = 0u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_stdout(&inputs),
                          (uint64_t)ORACLE_MATCH);

    /* Malformed inputs are inconclusive. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)diff_compare_stdout(NULL),
                          (uint64_t)ORACLE_INCONCLUSIVE);
}

/* ------------------------------------------------------------------ */
/* oracle_resolve_status battery (every decision row, incl. xfail)     */
/* ------------------------------------------------------------------ */

static void oracle_resolve_decision_table(void)
{
    /* MATCH */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_MATCH, false),
        (uint64_t)TEST_STATUS_PASS);
    /* A stale expected failure must stay visible (section 8). */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_MATCH, true),
        (uint64_t)TEST_STATUS_XPASS);
    /* MISMATCH: evidence, never an automatic failure. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_MISMATCH, false),
        (uint64_t)TEST_STATUS_UNRESOLVED);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_MISMATCH, true),
        (uint64_t)TEST_STATUS_XFAIL);
    /* INCONCLUSIVE: xfail cannot rescue missing evidence. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_INCONCLUSIVE, false),
        (uint64_t)TEST_STATUS_UNRESOLVED);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_INCONCLUSIVE, true),
        (uint64_t)TEST_STATUS_UNRESOLVED);
    /* INVALID_TEST: harness infrastructure error. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_INVALID_TEST, false),
        (uint64_t)TEST_STATUS_INFRA_ERROR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)oracle_resolve_status(ORACLE_INVALID_TEST, true),
        (uint64_t)TEST_STATUS_INFRA_ERROR);
}

/* ------------------------------------------------------------------ */
/* classify_outcome battery (architecture section 13 rows)             */
/* ------------------------------------------------------------------ */

static TestResult classify_make(TestStatus status, int compiler_exit,
                                int program_exit,
                                const char *skip_reason)
{
    TestResult result;

    result.test_id = "t";
    result.compiler = COMPILER_CANDIDATE;
    result.optimization = OPT_O0;
    result.status = status;
    result.compiler_exit_code = compiler_exit;
    result.program_exit_code = program_exit;
    result.duration_ms = 1u;
    result.failure_id = NULL;
    result.skip_reason = skip_reason;
    return result;
}

static void classify_non_failure_statuses_are_none(void)
{
    TestStatus statuses[5] = {
        TEST_STATUS_PASS, TEST_STATUS_SKIP, TEST_STATUS_XFAIL,
        TEST_STATUS_XPASS, TEST_STATUS_UNRESOLVED
    };

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(NULL, TEST_COMPILE_PASS),
        (uint64_t)FAIL_CLASS_NONE);
    for (size_t i = 0u; i < 5u; ++i) {
        TestResult r = classify_make(statuses[i], 1, 1, "reason");

        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
            (uint64_t)FAIL_CLASS_NONE);
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)classify_outcome(&r, TEST_DIFFERENTIAL),
            (uint64_t)FAIL_CLASS_NONE);
    }
}

static void classify_frontend_and_semantic_rows(void)
{
    TestResult r;

    /* Candidate rejects valid C23 source: frontend/conformance. */
    r = classify_make(TEST_STATUS_FAIL, 1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);
    r = classify_make(TEST_STATUS_FAIL, 2, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);

    /* Candidate accepts invalid source: semantic/constraint. */
    r = classify_make(TEST_STATUS_FAIL, 0, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_FAIL),
        (uint64_t)FAIL_SEMANTIC);

    /* compile_fail that failed while rejecting: diagnostic class. */
    r = classify_make(TEST_STATUS_FAIL, 1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_FAIL),
        (uint64_t)FAIL_DIAGNOSTIC);

    /* diagnostic kind: rejected-but-wrong diagnostics vs accepted
     * (missing) diagnostics. */
    r = classify_make(TEST_STATUS_FAIL, 3, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_DIAGNOSTIC),
        (uint64_t)FAIL_DIAGNOSTIC);
    r = classify_make(TEST_STATUS_FAIL, 0, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_DIAGNOSTIC),
        (uint64_t)FAIL_SEMANTIC);
}

static void classify_stage_rows(void)
{
    TestResult r;

    /* Runtime stage: compile succeeded, program missed the
     * expectation. */
    r = classify_make(TEST_STATUS_FAIL, 0, 1, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_RUN),
        (uint64_t)FAIL_RUNTIME);
    /* Compile stage on a run test: frontend. */
    r = classify_make(TEST_STATUS_FAIL, 1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_RUN),
        (uint64_t)FAIL_FRONTEND);
    /* Fuzz (generated programs run) follows the same stage rule. */
    r = classify_make(TEST_STATUS_FAIL, 0, 2, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_FUZZ),
        (uint64_t)FAIL_RUNTIME);
    r = classify_make(TEST_STATUS_FAIL, 127, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_FUZZ),
        (uint64_t)FAIL_FRONTEND);
    /* Differential/regression observe by phase. */
    r = classify_make(TEST_STATUS_FAIL, 0, 3, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_DIFFERENTIAL),
        (uint64_t)FAIL_RUNTIME);
    r = classify_make(TEST_STATUS_FAIL, 1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_REGRESSION),
        (uint64_t)FAIL_FRONTEND);
}

static void classify_crash_and_timeout_rows(void)
{
    TestResult r;

    /* Compiler signal (no exit status): compiler crash. */
    r = classify_make(TEST_STATUS_CRASH, -1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_FAIL),
        (uint64_t)FAIL_FRONTEND);
    /* Program crash on a run-kind test (compile finished): runtime. */
    r = classify_make(TEST_STATUS_CRASH, 0, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_RUN),
        (uint64_t)FAIL_RUNTIME);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_FUZZ),
        (uint64_t)FAIL_RUNTIME);
    /* Compile-only kind: the compiler is the only process. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);

    /* Timeout: same stage attribution. */
    r = classify_make(TEST_STATUS_TIMEOUT, -1, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_FAIL),
        (uint64_t)FAIL_FRONTEND);
    r = classify_make(TEST_STATUS_TIMEOUT, 0, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_RUN),
        (uint64_t)FAIL_RUNTIME);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_FRONTEND);
}

static void classify_infra_rows(void)
{
    TestResult r;

    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "workspace cannot be created");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_WORKSPACE);
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "manifest parse error");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_MANIFEST);
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "results storage write failed");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_STORAGE);
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "scheduler pool stalled");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_SCHEDULER);
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "reporting writer failed");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_REPORTING);
    /* Unrecognized/absent reasons default to the process layer. */
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0,
                      "spawn failed");
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_COMPILE_PASS),
        (uint64_t)FAIL_INFRA_PROCESS);
    r = classify_make(TEST_STATUS_INFRA_ERROR, 0, 0, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)classify_outcome(&r, TEST_DIFFERENTIAL),
        (uint64_t)FAIL_INFRA_PROCESS);
}

const SC_Test sc_differential_test_table[] = {
    { "differential/normalize_drops_linemarkers",
      normalize_drops_linemarkers },
    { "differential/normalize_collapses_whitespace",
      normalize_collapses_whitespace },
    { "differential/normalize_preserves_token_difference",
      normalize_preserves_token_difference },
    { "differential/compare_preprocessed_match_cases",
      compare_preprocessed_match_cases },
    { "differential/compare_preprocessed_mismatch_cases",
      compare_preprocessed_mismatch_cases },
    { "differential/compare_exit_codes", compare_exit_codes },
    { "differential/compare_stdout_exact_bytes",
      compare_stdout_exact_bytes },
    { "differential/oracle_resolve_decision_table",
      oracle_resolve_decision_table },
    { "differential/classify_non_failure_statuses_are_none",
      classify_non_failure_statuses_are_none },
    { "differential/classify_frontend_and_semantic_rows",
      classify_frontend_and_semantic_rows },
    { "differential/classify_stage_rows", classify_stage_rows },
    { "differential/classify_crash_and_timeout_rows",
      classify_crash_and_timeout_rows },
    { "differential/classify_infra_rows", classify_infra_rows },
};

const size_t sc_differential_test_table_count =
    sizeof(sc_differential_test_table) /
    sizeof(sc_differential_test_table[0]);
