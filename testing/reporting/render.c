/*
 * testing/reporting/render.c — the four renderers
 * (architecture section 17; ct_internal.h contract).
 *
 * Renderers read the full CtReport (summary + detail entries) and
 * write a buffer. They never print (the CLI prints the buffer) and
 * never execute tests. terminal is for local development; json and
 * junit for machines; markdown for reviewable validation reports.
 *
 * The jsonl escaper (testing/storage/jsonl.c) is the single escaping
 * authority: its prototype is declared locally because the frozen
 * testing/include surface owns no jsonl contract.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include <stddef.h>

/* The escaper lives in testing/storage/jsonl.c. */
bool ct_json_escape(SC_Buffer *buffer, const char *text);

/* ---- terminal -------------------------------------------------------------- */

static bool rt_line(SC_Buffer *out, const char *label, uint64_t value)
{
    return ct_append_str(out, label) && ct_append_u64(out, value) &&
           ct_append_char(out, '\n');
}

void render_terminal(const CtReport *report, SC_Buffer *out)
{
    const RunSummary *s;

    if (report == NULL || out == NULL) {
        return;
    }
    s = &report->summary;
    (void)ct_append_str(out, "=== ctest summary ===\n");
    (void)ct_append_str(out, "tests:        ");
    (void)ct_append_u64(out, (uint64_t)s->tests_total);
    (void)ct_append_str(out, " total, ");
    (void)ct_append_u64(out, (uint64_t)s->tests_executed);
    (void)ct_append_str(out, " executed, ");
    (void)ct_append_u64(out, (uint64_t)s->jobs_executed);
    (void)ct_append_str(out, " job results\n");
    (void)rt_line(out, "passed: ", s->passed);
    (void)rt_line(out, "failed: ", s->failed);
    (void)rt_line(out, "skipped: ", s->skipped);
    (void)rt_line(out, "xfailed: ", s->xfailed);
    (void)rt_line(out, "xpassed: ", s->xpassed);
    (void)rt_line(out, "unresolved: ", s->unresolved);
    (void)rt_line(out, "timeouts: ", s->timeouts);
    (void)rt_line(out, "crashes: ", s->crashes);
    (void)rt_line(out, "infra errors: ", s->infra_errors);
    (void)ct_append_str(out, "applicable pass rate: ");
    (void)ct_summary_append_rate(s, out);
    (void)ct_append_char(out, '\n');

    /*
     * Detail sections (architecture section 17: nothing silently
     * folded): every non-pass entry appears with its id, compiler,
     * status, and reason.
     */
    {
        size_t i;

        for (i = 0u; i < report->entry_count; ++i) {
            const CtResultEntry *e = &report->entries[i];

            if (e->status == TEST_STATUS_PASS) {
                continue;
            }
            (void)ct_append_str(out, "  ");
            (void)ct_append_str(out, e->test_id != NULL
                                       ? e->test_id : "(no id)");
            (void)ct_append_str(out, " [");
            (void)ct_append_str(out, compiler_kind_name(e->compiler));
            (void)ct_append_str(out, "/");
            (void)ct_append_str(out, test_status_name(e->status));
            (void)ct_append_str(out, "]");
            if (e->reason != NULL) {
                (void)ct_append_str(out, ": ");
                (void)ct_append_str(out, e->reason);
            }
            (void)ct_append_char(out, '\n');
        }
    }
}

/* ---- json ------------------------------------------------------------------- */

static bool rj_key_num(SC_Buffer *out, const char *key, uint64_t value,
                       bool comma)
{
    if (comma && !ct_append_char(out, ',')) {
        return false;
    }
    if (!ct_append_char(out, '"') || !ct_append_str(out, key) ||
        !ct_append_str(out, "\":")) {
        return false;
    }
    return ct_append_u64(out, value);
}

void render_json(const CtReport *report, SC_Buffer *out)
{
    const RunSummary *s;

    if (report == NULL || out == NULL) {
        return;
    }
    s = &report->summary;
    (void)ct_append_char(out, '{');
    (void)rj_key_num(out, "tests_total", (uint64_t)s->tests_total,
                     false);
    (void)rj_key_num(out, "tests_executed",
                     (uint64_t)s->tests_executed, true);
    (void)rj_key_num(out, "tests_passed",
                     (uint64_t)s->tests_passed, true);
    (void)rj_key_num(out, "tests_failed",
                     (uint64_t)s->tests_failed, true);
    (void)rj_key_num(out, "jobs_executed",
                     (uint64_t)s->jobs_executed, true);
    (void)rj_key_num(out, "passed", (uint64_t)s->passed, true);
    (void)rj_key_num(out, "failed", (uint64_t)s->failed, true);
    (void)rj_key_num(out, "skipped", (uint64_t)s->skipped, true);
    (void)rj_key_num(out, "xfailed", (uint64_t)s->xfailed, true);
    (void)rj_key_num(out, "xpassed", (uint64_t)s->xpassed, true);
    (void)rj_key_num(out, "unresolved", (uint64_t)s->unresolved, true);
    (void)rj_key_num(out, "timeouts", (uint64_t)s->timeouts, true);
    (void)rj_key_num(out, "crashes", (uint64_t)s->crashes, true);
    (void)rj_key_num(out, "infra_errors",
                     (uint64_t)s->infra_errors, true);
    (void)rj_key_num(out, "diff_compared",
                     (uint64_t)report->diff_compared, true);
    (void)rj_key_num(out, "diff_match",
                     (uint64_t)report->diff_match, true);
    (void)rj_key_num(out, "diff_mismatch",
                     (uint64_t)report->diff_mismatch, true);
    (void)rj_key_num(out, "diff_unresolved",
                     (uint64_t)report->diff_unresolved, true);
    (void)ct_append_char(out, '}');
}

/* ---- junit -------------------------------------------------------------------- */

void render_junit(const CtReport *report, SC_Buffer *out)
{
    const RunSummary *s;

    if (report == NULL || out == NULL) {
        return;
    }
    s = &report->summary;
    (void)ct_append_str(out,
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    /*
     * Units (review board W4-R3 F14): testsuite carries the
     * TEST-level totals only (tests, failures). Job-level counts
     * appear as per-testcase attributes; a jobs-level "skipped" on
     * the testsuite element could exceed tests and conflated the two
     * units exactly as section 17 forbids.
     */
    (void)ct_append_str(out, "<testsuites tests=\"");
    (void)ct_append_u64(out, (uint64_t)s->tests_total);
    (void)ct_append_str(out, "\" failures=\"");
    (void)ct_append_u64(out, (uint64_t)s->tests_failed);
    (void)ct_append_str(out, "\">\n");
    (void)ct_append_str(out, "  <testsuite name=\"ctest\" tests=\"");
    (void)ct_append_u64(out, (uint64_t)s->tests_total);
    (void)ct_append_str(out, "\" failures=\"");
    (void)ct_append_u64(out, (uint64_t)s->tests_failed);
    (void)ct_append_str(out, "\">\n");
    {
        size_t i;

        for (i = 0u; i < report->entry_count; ++i) {
            const CtResultEntry *e = &report->entries[i];

            (void)ct_append_str(out, "    <testcase name=\"");
            (void)ct_json_escape(out, e->test_id != NULL
                                         ? e->test_id : "(no id)");
            (void)ct_append_str(out, "\" classname=\"");
            (void)ct_append_str(out, compiler_kind_name(e->compiler));
            (void)ct_append_str(out, "\"");
            switch (e->status) {
            case TEST_STATUS_FAIL:
            case TEST_STATUS_CRASH:
            case TEST_STATUS_TIMEOUT:
            case TEST_STATUS_XPASS:
                (void)ct_append_str(out, "><failure type=\"");
                (void)ct_append_str(out, test_status_name(e->status));
                (void)ct_append_str(out, "\">");
                if (e->reason != NULL) {
                    (void)ct_json_escape(out, e->reason);
                }
                (void)ct_append_str(out, "</failure></testcase>\n");
                break;
            case TEST_STATUS_SKIP:
                (void)ct_append_str(out, "><skipped>");
                if (e->reason != NULL) {
                    (void)ct_json_escape(out, e->reason);
                }
                (void)ct_append_str(out, "</skipped></testcase>\n");
                break;
            default:
                (void)ct_append_str(out, "/>\n");
                break;
            }
        }
    }
    (void)ct_append_str(out, "  </testsuite>\n");
    (void)ct_append_str(out, "</testsuites>\n");
}

/* ---- markdown ------------------------------------------------------------------- */

static bool rm_cell(SC_Buffer *out, const char *label, uint64_t value)
{
    return ct_append_str(out, "| ") && ct_append_str(out, label) &&
           ct_append_str(out, " | ") && ct_append_u64(out, value) &&
           ct_append_str(out, " |\n");
}

void render_markdown(const CtReport *report, SC_Buffer *out)
{
    const RunSummary *s;

    if (report == NULL || out == NULL) {
        return;
    }
    s = &report->summary;
    (void)ct_append_str(out, "| metric | count |\n");
    (void)ct_append_str(out, "|---|---|\n");
    (void)rm_cell(out, "tests_total", (uint64_t)s->tests_total);
    (void)rm_cell(out, "passed", (uint64_t)s->passed);
    (void)rm_cell(out, "failed", (uint64_t)s->failed);
    (void)rm_cell(out, "skipped", (uint64_t)s->skipped);
    (void)rm_cell(out, "xfailed", (uint64_t)s->xfailed);
    (void)rm_cell(out, "xpassed", (uint64_t)s->xpassed);
    (void)rm_cell(out, "unresolved", (uint64_t)s->unresolved);
    (void)rm_cell(out, "timeouts", (uint64_t)s->timeouts);
    (void)rm_cell(out, "crashes", (uint64_t)s->crashes);
    (void)rm_cell(out, "infra_errors", (uint64_t)s->infra_errors);
    (void)rm_cell(out, "diff_match", (uint64_t)report->diff_match);
}
