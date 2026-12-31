/*
 * testing/reporting/summary.c — the result fold and the applicable
 * pass rate (architecture section 17; ct_internal.h contract).
 *
 * The fold is the single authority for every counter in the report:
 * the runner streams one TestResult per finished job through
 * ct_summary_fold and the renderers only read the resulting CtReport.
 *
 * Counting rules (frozen-contract interpretations, recorded here):
 *   - jobs_executed counts folded results (skips included);
 *     tests_total counts each DISTINCT test id once; tests_executed
 *     counts distinct ids with at least one non-SKIP, non-INFRA
 *     result;
 *   - the job-level status counters count RESULTS (a test exercised
 *     at two optimization levels contributes two results and one
 *     tests_total);
 *   - test-level verdicts: tests_failed counts distinct ids with at
 *     least one FAIL, XPASS, CRASH, or TIMEOUT result; tests_passed
 *     counts distinct ids whose results include a PASS and no bad
 *     result (an id moves out of tests_passed when its first bad
 *     result lands). Ids whose results are all skips appear in
 *     neither count;
 *   - the applicable pass rate is tests_passed /
 *     (tests_passed + tests_failed) — JOB-level skip counts must
 *     never form a denominator against the test-level total (the
 *     wave 4 integration finding: 54 tests with 148 skipped jobs
 *     printed "n/a"). A zero denominator means "nothing applicable"
 *     and reporters print "n/a" rather than an invented percentage;
 *   - every result appends one detail entry (passes included) so
 *     renderers can emit a testcase per test id;
 *   - agreement-style percentages are NEVER computed here (section
 *     17: differential agreement counts are evidence, not a
 *     correctness percentage).
 *
 * ct_summary_init zeroes entry_capacity_hint EXPLICITLY: it lives in
 * CtSummaryState, not the report, and a stale nonzero capacity from
 * a reused stack slot makes the fold skip the first entries growth
 * and write through NULL entries (the wave 4 SEGV; invisible to ASan
 * because its fresh stack pages zero the garbage).
 *
 * Memory: every id/reason/failure-id string is COPIED into the fold
 * state's arena (the harness arena in the CLI), so the report
 * outlives the per-run arena that produced the results.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include <stddef.h>

/* ---- id table (sorted by id, binary search) --------------------------- */

static bool ct_ids_find(const struct CtSummaryId *ids, size_t count,
                        const char *id, size_t *pos_out)
{
    size_t lo = 0u;
    size_t hi = count;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const char *a = ids[mid].id;
        const char *b = id;
        size_t k = 0u;

        while (a[k] != '\0' && b[k] != '\0' && a[k] == b[k]) {
            ++k;
        }
        if (a[k] == b[k]) {
            *pos_out = mid;
            return true;
        }
        if (a[k] < b[k]) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    *pos_out = lo;
    return false;
}

static bool ct_ids_grow(CtSummaryState *state)
{
    SC_Arena *ar = (SC_Arena *)state->arena;
    size_t new_capacity = state->id_capacity == 0u
                              ? 32u
                              : state->id_capacity * 2u;
    struct CtSummaryId *grown;

    grown = (struct CtSummaryId *)sc_arena_alloc(
        ar, new_capacity * sizeof(struct CtSummaryId),
        (size_t)_Alignof(struct CtSummaryId));
    if (grown == NULL) {
        return false;
    }
    if (state->id_count != 0u) {
        size_t i;

        for (i = 0u; i < state->id_count; ++i) {
            grown[i] = state->ids[i];
        }
    }
    state->ids = grown;
    state->id_capacity = new_capacity;
    return true;
}

/* ---- entries ------------------------------------------------------------ */

static bool ct_entries_grow(CtSummaryState *state)
{
    SC_Arena *ar = (SC_Arena *)state->arena;
    size_t new_capacity = state->entry_capacity_hint == 0u
                              ? 32u
                              : state->entry_capacity_hint * 2u;
    CtResultEntry *grown;

    grown = (CtResultEntry *)sc_arena_alloc(
        ar, new_capacity * sizeof(CtResultEntry),
        (size_t)_Alignof(CtResultEntry));
    if (grown == NULL) {
        return false;
    }
    if (state->report.entry_count != 0u) {
        size_t i;

        for (i = 0u; i < state->report.entry_count; ++i) {
            grown[i] = state->report.entries[i];
        }
    }
    state->report.entries = grown;
    state->entry_capacity_hint = new_capacity;
    return true;
}

/* ---- init ---------------------------------------------------------------- */

void ct_summary_init(CtSummaryState *state, void *arena)
{
    if (state == NULL) {
        return;
    }
    /* Zero every report field by name (no padding state to miss). */
    state->report.summary.tests_total = 0u;
    state->report.summary.tests_executed = 0u;
    state->report.summary.tests_passed = 0u;
    state->report.summary.tests_failed = 0u;
    state->report.summary.jobs_executed = 0u;
    state->report.summary.passed = 0u;
    state->report.summary.failed = 0u;
    state->report.summary.skipped = 0u;
    state->report.summary.xfailed = 0u;
    state->report.summary.xpassed = 0u;
    state->report.summary.unresolved = 0u;
    state->report.summary.timeouts = 0u;
    state->report.summary.crashes = 0u;
    state->report.summary.infra_errors = 0u;
    state->report.diff_compared = 0u;
    state->report.diff_match = 0u;
    state->report.diff_mismatch = 0u;
    state->report.diff_unresolved = 0u;
    state->report.entries = NULL;
    state->report.entry_count = 0u;
    state->ids = NULL;
    state->id_count = 0u;
    state->id_capacity = 0u;
    /*
     * THE WAVE 4 RULE: this field is in the STATE, not the report; a
     * stale nonzero value here skips the first entries growth and
     * the fold writes through NULL report.entries (a deterministic
     * SEGV that only appears when earlier stack use left garbage).
     */
    state->entry_capacity_hint = 0u;
    state->arena = arena;
}

/* ---- fold ----------------------------------------------------------------- */

bool ct_summary_fold(CtSummaryState *state, const TestResult *result,
                     FailureClass klass)
{
    SC_Arena *ar;
    RunSummary *summary;
    size_t pos;
    bool exists;
    char *id_copy;

    if (state == NULL || result == NULL ||
        result->test_id == NULL || state->arena == NULL) {
        return false;
    }
    ar = (SC_Arena *)state->arena;
    summary = &state->report.summary;
    ++summary->jobs_executed;

    exists = ct_ids_find(state->ids, state->id_count, result->test_id,
                         &pos);
    if (exists) {
        id_copy = state->ids[pos].id;
    } else {
        if (state->id_count == state->id_capacity &&
            !ct_ids_grow(state)) {
            return false;
        }
        id_copy = ct_strdup(ar, result->test_id);
        if (id_copy == NULL) {
            return false;
        }
        {
            size_t i = state->id_count;

            while (i > pos) {
                state->ids[i] = state->ids[i - 1u];
                --i;
            }
        }
        state->ids[pos].id = id_copy;
        state->ids[pos].executed = false;
        state->ids[pos].any_pass = false;
        state->ids[pos].any_bad = false;
        ++state->id_count;
        ++summary->tests_total;
    }

    /* Test-level verdict bookkeeping (the wave 4 rules). */
    {
        bool was_pass = state->ids[pos].any_pass;

        state->ids[pos].any_pass =
            was_pass || result->status == TEST_STATUS_PASS;
        if (result->status == TEST_STATUS_FAIL ||
            result->status == TEST_STATUS_XPASS ||
            result->status == TEST_STATUS_CRASH ||
            result->status == TEST_STATUS_TIMEOUT) {
            if (!state->ids[pos].any_bad) {
                state->ids[pos].any_bad = true;
                ++summary->tests_failed;
                /* An id that already counted as a pure passer moves
                 * to tests_failed when its first bad result lands. */
                if (was_pass) {
                    --summary->tests_passed;
                }
            }
        } else if (result->status == TEST_STATUS_PASS &&
                   !state->ids[pos].any_bad) {
            /* First PASS of a clean id: count once. */
            if (!was_pass) {
                ++summary->tests_passed;
            }
        }
    }
    if (result->status != TEST_STATUS_SKIP &&
        result->status != TEST_STATUS_INFRA_ERROR &&
        !state->ids[pos].executed) {
        state->ids[pos].executed = true;
        ++summary->tests_executed;
    }

    /* Job-level status counters. */
    switch (result->status) {
    case TEST_STATUS_PASS:
        ++summary->passed;
        break;
    case TEST_STATUS_FAIL:
        ++summary->failed;
        break;
    case TEST_STATUS_SKIP:
        ++summary->skipped;
        break;
    case TEST_STATUS_XFAIL:
        ++summary->xfailed;
        break;
    case TEST_STATUS_XPASS:
        ++summary->xpassed;
        break;
    case TEST_STATUS_UNRESOLVED:
        ++summary->unresolved;
        break;
    case TEST_STATUS_TIMEOUT:
        ++summary->timeouts;
        break;
    case TEST_STATUS_CRASH:
        ++summary->crashes;
        break;
    case TEST_STATUS_INFRA_ERROR:
        ++summary->infra_errors;
        break;
    default:
        return false; /* unknown status: refuse to fold */
    }

    /* One detail entry per result (passes included; renderers
     * filter by status — nothing is silently folded). */
    if (state->report.entry_count == state->entry_capacity_hint &&
        !ct_entries_grow(state)) {
        return false;
    }
    {
        CtResultEntry *entry =
            &state->report.entries[state->report.entry_count];
        char *reason = result->skip_reason != NULL
                           ? ct_strdup(ar, result->skip_reason)
                           : NULL;
        char *failure_id = result->failure_id != NULL
                               ? ct_strdup(ar, result->failure_id)
                               : NULL;

        /*
         * Review board W4-R3 F13: an exhausted arena silently
         * dropped the skip reason while the fold returned true —
         * exactly the "skips carry a reason by construction"
         * invariant the architecture forbids violating. Fail the
         * fold so the runner flags the infrastructure error.
         */
        if ((result->skip_reason != NULL && reason == NULL) ||
            (result->failure_id != NULL && failure_id == NULL)) {
            return false;
        }
        entry->test_id = id_copy;
        entry->reason = reason;
        entry->failure_id = failure_id;
        entry->status = result->status;
        entry->failure_class = klass;
        entry->compiler = result->compiler;
        entry->optimization = result->optimization;
        ++state->report.entry_count;
    }
    return true;
}

/* ---- applicable pass rate ------------------------------------------------- */

bool ct_summary_rate(const RunSummary *summary, uint64_t *numerator,
                     uint64_t *denominator)
{
    if (summary == NULL || numerator == NULL || denominator == NULL) {
        return false;
    }
    *numerator = (uint64_t)summary->tests_passed;
    *denominator = (uint64_t)summary->tests_passed +
                   (uint64_t)summary->tests_failed;
    if (*denominator == 0u) {
        return false; /* nothing applicable: no invented rate */
    }
    return true;
}

bool ct_summary_append_rate(const RunSummary *summary, SC_Buffer *out)
{
    uint64_t num = 0u;
    uint64_t den = 0u;
    uint64_t scaled;

    if (!ct_summary_rate(summary, &num, &den)) {
        return ct_append_str(out, "n/a");
    }
    if (!ct_append_u64(out, num) || !ct_append_char(out, '/') ||
        !ct_append_u64(out, den) || !ct_append_char(out, ' ')) {
        return false;
    }
    /* One decimal digit through fixed-point permille (no floating
     * point anywhere in the harness). */
    if (!ct_checked_mul_u64(num, 1000u, &scaled)) {
        return ct_append_str(out, "(n/a)");
    }
    {
        uint64_t permille = scaled / den;
        uint64_t whole = permille / 10u;
        uint64_t frac = permille % 10u;

        if (!ct_append_char(out, '(') ||
            !ct_append_u64(out, whole) ||
            !ct_append_char(out, '.') ||
            !ct_append_u64(out, frac) ||
            !ct_append_str(out, "%)")) {
            return false;
        }
    }
    return true;
}
