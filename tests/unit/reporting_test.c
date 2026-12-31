/*
 * Reporting unit tests (testing/reporting/summary.c + render.c;
 * architecture section 17). Fold battery plus render-content checks
 * through a buffer (renderers never print).
 *
 * The wave 4 rules pinned here: test-level verdict counting (the
 * applicable rate stays well defined when many JOB results are
 * skips) and the fold's entry growth from a freshly initialized
 * state on a REUSED stack slot (the init bug this suite found).
 */

#include "testing/core/ct_internal.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "scstd/memory.h"
#include "test_harness.h"

#include <stddef.h>

static TestResult make_result(const char *id, TestStatus status)
{
    TestResult r;

    sc_memset(&r, 0, sizeof(r));
    r.test_id = id;
    r.compiler = COMPILER_CANDIDATE;
    r.optimization = OPT_O0;
    r.status = status;
    return r;
}

static int render_contains(void (*fn)(const CtReport *, SC_Buffer *),
                           const CtReport *report,
                           const char *needle)
{
    SC_Arena arena;
    SC_Buffer buffer;
    SC_Bytes bytes;
    size_t needle_len = ct_cstr_len(needle);
    size_t i;

    if (sc_arena_init(&arena, 0u, 0u) != SC_OK ||
        sc_buffer_init(&buffer, &arena, 0u) != SC_OK) {
        return -1;
    }
    fn(report, &buffer);
    /* Terminate before the byte scan (render payloads are not NUL
     * terminated; review board W4-R3 F10c). */
    (void)ct_append_char(&buffer, '\0');
    bytes = sc_buffer_bytes(&buffer);
    for (i = 0u; i + needle_len <= bytes.length; ++i) {
        const char *text = (const char *)bytes.data;
        size_t j;

        for (j = 0u; j < needle_len; ++j) {
            if (text[i + j] != needle[j]) {
                break;
            }
        }
        if (j == needle_len) {
            sc_arena_destroy(&arena);
            return 1;
        }
    }
    sc_arena_destroy(&arena);
    return 0;
}

static void fold_status_battery(void)
{
    SC_Arena arena;
    CtSummaryState state;
    RunSummary *s;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    s = &state.report.summary;

    r = make_result("a.pass", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    r = make_result("b.fail", TEST_STATUS_FAIL);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    r = make_result("c.skip", TEST_STATUS_SKIP);
    r.skip_reason = "not applicable here";
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    r = make_result("d.xfail", TEST_STATUS_XFAIL);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    r = make_result("e.xpass", TEST_STATUS_XPASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    r = make_result("f.unres", TEST_STATUS_UNRESOLVED);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    r = make_result("g.timeout", TEST_STATUS_TIMEOUT);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    r = make_result("h.crash", TEST_STATUS_CRASH);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    r = make_result("i.infra", TEST_STATUS_INFRA_ERROR);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_INFRA_PROCESS));

    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_total, 9u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->jobs_executed, 9u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->passed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->failed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->skipped, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->xfailed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->xpassed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->unresolved, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->timeouts, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->crashes, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->infra_errors, 1u);
    /* Test level: 1 pure passer; bad ids = FAIL, XPASS, CRASH,
     * TIMEOUT (XFAIL and UNRESOLVED are NOT bad verdicts) = 4. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_passed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_failed, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)state.report.entry_count, 9u);
    sc_arena_destroy(&arena);
}

static void fold_job_vs_test_levels(void)
{
    SC_Arena arena;
    CtSummaryState state;
    RunSummary *s;
    size_t i;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    s = &state.report.summary;
    for (i = 0u; i < 4u; ++i) {
        TestResult r =
            make_result("multi", (i < 2u) ? TEST_STATUS_PASS
                                         : TEST_STATUS_SKIP);

        r.optimization = (i % 2u == 0u) ? OPT_O0 : OPT_O2;
        SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_total, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->jobs_executed, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->passed, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->skipped, 2u);
    /* The wave 4 rate rule: test-level counters stay well defined. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_passed, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_failed, 0u);
    {
        uint64_t num = 0u;
        uint64_t den = 0u;

        SC_TEST_ASSERT(ct_summary_rate(s, &num, &den));
        SC_TEST_ASSERT_EQ_U64(num, 1u);
        SC_TEST_ASSERT_EQ_U64(den, 1u);
    }
    sc_arena_destroy(&arena);
}

static void pass_then_fail_moves_between_counts(void)
{
    SC_Arena arena;
    CtSummaryState state;
    RunSummary *s;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    s = &state.report.summary;
    r = make_result("flip", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_passed, 1u);
    r = make_result("flip", TEST_STATUS_FAIL);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_passed, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_failed, 1u);
    sc_arena_destroy(&arena);
}

static void init_on_reused_stack_slot(void)
{
    /*
     * The wave 4 SEGV this suite found: ct_summary_init must clear
     * entry_capacity_hint even when the CtSummaryState slot holds
     * garbage from earlier stack use. Fill a state, fold into it,
     * then re-init THE SAME storage and fold again: the second fold
     * must not write through a stale entries pointer.
     */
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;
    RunSummary *s;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("first", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    SC_TEST_ASSERT(state.entry_capacity_hint != 0u); /* grown once */

    /* Re-init the same storage (a caller reusing its local). */
    ct_summary_init(&state, &arena);
    SC_TEST_ASSERT_EQ_U64((uint64_t)state.entry_capacity_hint, 0u);
    SC_TEST_ASSERT(state.report.entries == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)state.report.entry_count, 0u);
    r = make_result("second", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    s = &state.report.summary;
    SC_TEST_ASSERT_EQ_U64((uint64_t)s->tests_total, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)state.report.entry_count, 1u);
    sc_arena_destroy(&arena);
}

static void rate_empty_is_not_invented(void)
{
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("only.skip", TEST_STATUS_SKIP);
    r.skip_reason = "nothing here";
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    {
        uint64_t num = 0u;
        uint64_t den = 0u;

        SC_TEST_ASSERT(!ct_summary_rate(&state.report.summary, &num,
                                        &den));
    }
    sc_arena_destroy(&arena);
}

static void terminal_render_content(void)
{
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("render.one", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    {
        const CtReport *rep = &state.report;

        SC_TEST_ASSERT(render_contains(render_terminal, rep,
                                       "applicable pass rate") == 1);
        SC_TEST_ASSERT(render_contains(render_terminal, rep,
                                       "passed:") == 1);
        SC_TEST_ASSERT(render_contains(render_terminal, rep, "1/1") == 1);
    }
    sc_arena_destroy(&arena);
}

static void json_render_well_formed(void)
{
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("render.json", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    {
        const CtReport *rep = &state.report;

        SC_TEST_ASSERT(render_contains(render_json, rep,
                                       "\"tests_total\"") == 1);
        SC_TEST_ASSERT(render_contains(render_json, rep,
                                       "\"passed\"") == 1);
        SC_TEST_ASSERT(render_contains(render_json, rep, "{") == 1);
        SC_TEST_ASSERT(render_contains(render_json, rep, "}") == 1);
    }
    sc_arena_destroy(&arena);
}

static void junit_render_structure(void)
{
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("render.junit", TEST_STATUS_PASS);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_CLASS_NONE));
    {
        const CtReport *rep = &state.report;

        SC_TEST_ASSERT(render_contains(render_junit, rep,
                                       "<testsuites") == 1);
        SC_TEST_ASSERT(render_contains(render_junit, rep,
                                       "<testsuite") == 1);
        SC_TEST_ASSERT(render_contains(render_junit, rep,
                                       "<testcase") == 1);
    }
    sc_arena_destroy(&arena);
}

static void markdown_render_table(void)
{
    SC_Arena arena;
    CtSummaryState state;
    TestResult r;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    ct_summary_init(&state, &arena);
    r = make_result("render.md", TEST_STATUS_FAIL);
    SC_TEST_ASSERT(ct_summary_fold(&state, &r, FAIL_FRONTEND));
    {
        const CtReport *rep = &state.report;

        SC_TEST_ASSERT(render_contains(render_markdown, rep, "|") == 1);
        SC_TEST_ASSERT(render_contains(render_markdown, rep,
                                       "passed") == 1);
        SC_TEST_ASSERT(render_contains(render_markdown, rep,
                                       "failed") == 1);
    }
    sc_arena_destroy(&arena);
}

const SC_Test sc_reporting_test_table[] = {
    {"reporting/fold_status_battery", fold_status_battery},
    {"reporting/fold_job_vs_test_levels", fold_job_vs_test_levels},
    {"reporting/pass_then_fail_moves_counts",
     pass_then_fail_moves_between_counts},
    {"reporting/init_on_reused_stack_slot", init_on_reused_stack_slot},
    {"reporting/rate_empty_not_invented", rate_empty_is_not_invented},
    {"reporting/terminal_content", terminal_render_content},
    {"reporting/json_well_formed", json_render_well_formed},
    {"reporting/junit_structure", junit_render_structure},
    {"reporting/markdown_table", markdown_render_table},
};

const size_t sc_reporting_test_table_count =
    sizeof(sc_reporting_test_table) / sizeof(sc_reporting_test_table[0]);
