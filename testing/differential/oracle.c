/*
 * testing/differential/oracle.c — oracle status resolution and failure
 * classification (architecture sections 11 and 13; the declarations
 * live in the internal oracle.h, which the frozen ctest.h/test_types.h
 * deliberately omit).
 *
 * Resolution policy: a mismatch is evidence, never an automatically
 * confirmed defect (section 19.5). An unexpected pass of an expected
 * failure stays visible as XPASS (section 8: stale expected failures
 * must not rot unnoticed; RunSummary.xpassed counts them). No
 * OracleDecision maps to SKIP: skips are runner-level decisions
 * (missing compiler, inapplicable configuration, ineligible test)
 * that carry a reason by construction (section 19.4) and never arise
 * from comparison evidence.
 *
 * Classification policy: classify_outcome is the observer-level
 * mapping of a finished result onto the section 13 taxonomy. The
 * frozen TestResult carries no per-phase signal field, so phase
 * attribution follows the documented convention: compiler_exit_code
 * == -1 means the compile phase produced no exit status (signal,
 * timeout, spawn error) and the failure belongs to the compiler;
 * compiler_exit_code == 0 on a run-kind test means the compile
 * succeeded and a CRASH/TIMEOUT/FAIL belongs to the program phase.
 * FAIL_CODEGEN and FAIL_OPTIMIZER are never guessed here: they need
 * eligibility and stage knowledge the runner owns (section 11); the
 * runner may refine a FAIL_RUNTIME observation into them.
 */

#include "testing/differential/oracle.h"

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Small bounded text helpers (no <string.h>: -Iscstd shadows it)      */
/* ------------------------------------------------------------------ */

static size_t oracle_cstr_len(const char *s)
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

/* Substring search used on skip_reason text only (short strings). */
static bool oracle_contains(const char *haystack, const char *needle)
{
    size_t hlen = oracle_cstr_len(haystack);
    size_t nlen = oracle_cstr_len(needle);

    if (nlen == 0u || hlen < nlen) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= hlen; ++i) {
        size_t j = 0u;

        while (j < nlen && haystack[i + j] == needle[j]) {
            ++j;
        }
        if (j == nlen) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* oracle_resolve_status                                               */
/* ------------------------------------------------------------------ */

TestStatus oracle_resolve_status(OracleDecision decision, bool xfail)
{
    switch (decision) {
    case ORACLE_MATCH:
        /* MATCH + xfail is XPASS: the expected failure no longer
         * reproduces; the report keeps it visible (section 8). */
        return xfail ? TEST_STATUS_XPASS : TEST_STATUS_PASS;
    case ORACLE_MISMATCH:
        /* Evidence only: XFAIL when the mismatch was expected,
         * UNRESOLVED otherwise — never an automatic FAIL. */
        return xfail ? TEST_STATUS_XFAIL : TEST_STATUS_UNRESOLVED;
    case ORACLE_INCONCLUSIVE:
        return TEST_STATUS_UNRESOLVED;
    case ORACLE_INVALID_TEST:
        /* The test itself is invalid (ineligible semantics, bad
         * expectation): harness infrastructure, not a compiler
         * observation. */
        return TEST_STATUS_INFRA_ERROR;
    default:
        /* Unknown decision values stay unresolved, never failed. */
        return TEST_STATUS_UNRESOLVED;
    }
}

/* ------------------------------------------------------------------ */
/* classify_outcome                                                    */
/* ------------------------------------------------------------------ */

/* Kinds whose pipeline executes the compiled program. */
static bool classify_kind_runs_program(TestKind kind)
{
    return kind == TEST_COMPILE_RUN || kind == TEST_FUZZ;
}

/* Compile-phase attribution: the compiler process did not succeed. */
static bool classify_compiler_phase(const TestResult *result)
{
    /* -1 is the documented no-exit-status marker (signal, timeout,
     * spawn error); any nonzero code is a rejected compilation. */
    return result->compiler_exit_code != 0;
}

static FailureClass classify_infra(const TestResult *result)
{
    const char *reason = result->skip_reason;

    if (reason == NULL) {
        return FAIL_INFRA_PROCESS; /* default observer: process layer */
    }
    if (oracle_contains(reason, "workspace")) {
        return FAIL_INFRA_WORKSPACE;
    }
    if (oracle_contains(reason, "manifest")) {
        return FAIL_INFRA_MANIFEST;
    }
    if (oracle_contains(reason, "storage")) {
        return FAIL_INFRA_STORAGE;
    }
    if (oracle_contains(reason, "scheduler")) {
        return FAIL_INFRA_SCHEDULER;
    }
    if (oracle_contains(reason, "reporting") ||
        oracle_contains(reason, "report")) {
        return FAIL_INFRA_REPORTING;
    }
    return FAIL_INFRA_PROCESS;
}

static FailureClass classify_fail(const TestResult *result, TestKind kind)
{
    bool compile_rejected = result->compiler_exit_code != 0;

    switch (kind) {
    case TEST_COMPILE_PASS:
        /* Valid source the candidate rejected: frontend/conformance
         * defect (section 13 table, row 1). */
        return FAIL_FRONTEND;
    case TEST_COMPILE_FAIL:
        /* Invalid source must be rejected; FAIL means it was
         * accepted (semantic/constraint defect) or the rejection
         * itself was somehow flagged — the latter keeps the
         * diagnostic class. */
        return compile_rejected ? FAIL_DIAGNOSTIC : FAIL_SEMANTIC;
    case TEST_COMPILE_DIAGNOSTIC:
        /* Diagnostic checks: either the diagnostics were wrong while
         * the source was rejected, or the source was accepted and
         * the required diagnostic never appeared. */
        return compile_rejected ? FAIL_DIAGNOSTIC : FAIL_SEMANTIC;
    case TEST_COMPILE_RUN:
    case TEST_FUZZ:
        /* Compile phase failure -> frontend; compiled program that
         * did not meet the runtime expectation -> runtime. */
        return classify_compiler_phase(result) ? FAIL_FRONTEND
                                               : FAIL_RUNTIME;
    case TEST_DIFFERENTIAL:
    case TEST_REGRESSION:
    default:
        /* Observation-driven kinds: attribute by phase; the runner
         * refines with eligibility and stage knowledge. */
        return classify_compiler_phase(result) ? FAIL_FRONTEND
                                               : FAIL_RUNTIME;
    }
}

static FailureClass classify_crash_or_timeout(const TestResult *result,
                                              TestKind kind)
{
    /*
     * compiler_exit_code == -1: the compile phase has no exit status,
     * so the signal/timeout belongs to the compiler. Otherwise the
     * compile finished; on run-kind tests the program phase owns the
     * crash/timeout, and on compile-only kinds the compiler is the
     * only process that ran.
     */
    if (result->compiler_exit_code == -1) {
        return FAIL_FRONTEND;
    }
    if (classify_kind_runs_program(kind) && result->compiler_exit_code == 0) {
        return FAIL_RUNTIME;
    }
    return FAIL_FRONTEND;
}

FailureClass classify_outcome(const TestResult *result, TestKind kind)
{
    if (result == NULL) {
        return FAIL_CLASS_NONE;
    }

    switch (result->status) {
    case TEST_STATUS_FAIL:
        return classify_fail(result, kind);
    case TEST_STATUS_CRASH:
    case TEST_STATUS_TIMEOUT:
        return classify_crash_or_timeout(result, kind);
    case TEST_STATUS_INFRA_ERROR:
        return classify_infra(result);
    case TEST_STATUS_PASS:
    case TEST_STATUS_SKIP:
    case TEST_STATUS_XFAIL:
    case TEST_STATUS_XPASS:
    case TEST_STATUS_UNRESOLVED:
    default:
        /* Non-failure observations never carry a defect class;
         * unresolved evidence is never a classified defect. */
        return FAIL_CLASS_NONE;
    }
}
