/*
 * testing/core/test_types.c — shared data model helpers
 * (testing/include/test_types.h contract; architecture section 4).
 *
 * Enum to spelling and spelling to enum tables for reports,
 * manifests, and JSONL records. The parse helpers are exact-match,
 * case-sensitive over the documented spellings; a nonmatching
 * spelling returns false and leaves the out parameter untouched.
 *
 * This file is the one testing/core source the wave 4 checkpoint 2
 * Makefile already links into the test binary (the .gitignore 'core'
 * pattern had silently excluded it from that push; restored with the
 * root-anchored pattern and this file in checkpoint 3).
 *
 * No stdio, no heap: fixed tables only.
 */

#include "test_types.h"

#include <stddef.h>

/* ---- TestKind --------------------------------------------------------- */

static const char *const ct_kind_names[] = {
    "compile_pass",
    "compile_fail",
    "diagnostic",
    "compile_run",
    "differential",
    "fuzz",
    "regression",
};

const char *test_kind_name(TestKind kind)
{
    if ((size_t)kind >=
        sizeof(ct_kind_names) / sizeof(ct_kind_names[0])) {
        return "unknown";
    }
    return ct_kind_names[kind];
}

bool test_kind_parse(const char *spelling, size_t length, TestKind *out)
{
    size_t i;

    if (spelling == NULL) {
        return false;
    }
    for (i = 0u; i < sizeof(ct_kind_names) / sizeof(ct_kind_names[0]);
         ++i) {
        const char *name = ct_kind_names[i];
        size_t n = 0u;

        while (name[n] != '\0') {
            ++n;
        }
        if (n == length) {
            size_t j;

            for (j = 0u; j < n; ++j) {
                if (spelling[j] != name[j]) {
                    break;
                }
            }
            if (j == n) {
                *out = (TestKind)i;
                return true;
            }
        }
    }
    return false;
}

/* ---- TestStatus -------------------------------------------------------- */

static const char *const ct_status_names[] = {
    "PASS",
    "FAIL",
    "SKIP",
    "XFAIL",
    "XPASS",
    "UNRESOLVED",
    "TIMEOUT",
    "CRASH",
    "INFRA_ERROR",
};

const char *test_status_name(TestStatus status)
{
    if ((size_t)status >=
        sizeof(ct_status_names) / sizeof(ct_status_names[0])) {
        return "unknown";
    }
    return ct_status_names[status];
}

bool test_status_parse(const char *spelling, size_t length,
                       TestStatus *out)
{
    size_t i;

    if (spelling == NULL) {
        return false;
    }
    for (i = 0u;
         i < sizeof(ct_status_names) / sizeof(ct_status_names[0]);
         ++i) {
        const char *name = ct_status_names[i];
        size_t n = 0u;

        while (name[n] != '\0') {
            ++n;
        }
        if (n == length) {
            size_t j;

            for (j = 0u; j < n; ++j) {
                if (spelling[j] != name[j]) {
                    break;
                }
            }
            if (j == n) {
                *out = (TestStatus)i;
                return true;
            }
        }
    }
    return false;
}

/* ---- CompilerKind ------------------------------------------------------ */

static const char *const ct_compiler_names[] = {
    "candidate",
    "gcc",
    "clang",
};

const char *compiler_kind_name(CompilerKind kind)
{
    if ((size_t)kind >=
        sizeof(ct_compiler_names) / sizeof(ct_compiler_names[0])) {
        return "unknown";
    }
    return ct_compiler_names[kind];
}

bool compiler_kind_parse(const char *spelling, size_t length,
                         CompilerKind *out)
{
    size_t i;

    if (spelling == NULL) {
        return false;
    }
    for (i = 0u;
         i < sizeof(ct_compiler_names) / sizeof(ct_compiler_names[0]);
         ++i) {
        const char *name = ct_compiler_names[i];
        size_t n = 0u;

        while (name[n] != '\0') {
            ++n;
        }
        if (n == length) {
            size_t j;

            for (j = 0u; j < n; ++j) {
                if (spelling[j] != name[j]) {
                    break;
                }
            }
            if (j == n) {
                *out = (CompilerKind)i;
                return true;
            }
        }
    }
    return false;
}

/* ---- OptimizationLevel -------------------------------------------------- */

static const char *const ct_opt_names[] = {
    "O0",
    "O1",
    "O2",
    "O3",
    "OS",
};

const char *optimization_level_name(OptimizationLevel level)
{
    if ((size_t)level >=
        sizeof(ct_opt_names) / sizeof(ct_opt_names[0])) {
        return "unknown";
    }
    return ct_opt_names[level];
}

bool optimization_level_parse(const char *spelling, size_t length,
                              OptimizationLevel *out)
{
    size_t i;

    if (spelling == NULL) {
        return false;
    }
    for (i = 0u;
         i < sizeof(ct_opt_names) / sizeof(ct_opt_names[0]); ++i) {
        const char *name = ct_opt_names[i];
        size_t n = 0u;

        while (name[n] != '\0') {
            ++n;
        }
        if (n == length) {
            size_t j;

            for (j = 0u; j < n; ++j) {
                if (spelling[j] != name[j]) {
                    break;
                }
            }
            if (j == n) {
                *out = (OptimizationLevel)i;
                return true;
            }
        }
    }
    return false;
}

/* ---- FailureClass ------------------------------------------------------- */

static const char *const ct_failure_class_names[] = {
    "none",
    "frontend",
    "diagnostic",
    "semantic",
    "codegen",
    "optimizer",
    "runtime",
    "infra-process",
    "infra-workspace",
    "infra-scheduler",
    "infra-manifest",
    "infra-storage",
    "infra-reporting",
};

const char *failure_class_name(FailureClass klass)
{
    if ((size_t)klass >=
        sizeof(ct_failure_class_names) /
            sizeof(ct_failure_class_names[0])) {
        return "unknown";
    }
    return ct_failure_class_names[klass];
}

bool failure_class_parse(const char *spelling, size_t length,
                         FailureClass *out)
{
    size_t i;

    if (spelling == NULL) {
        return false;
    }
    for (i = 0u;
         i < sizeof(ct_failure_class_names) /
                 sizeof(ct_failure_class_names[0]);
         ++i) {
        const char *name = ct_failure_class_names[i];
        size_t n = 0u;

        while (name[n] != '\0') {
            ++n;
        }
        if (n == length) {
            size_t j;

            for (j = 0u; j < n; ++j) {
                if (spelling[j] != name[j]) {
                    break;
                }
            }
            if (j == n) {
                *out = (FailureClass)i;
                return true;
            }
        }
    }
    return false;
}

bool failure_class_is_infrastructure(FailureClass klass)
{
    return klass >= FAIL_INFRA_PROCESS &&
           klass <= FAIL_INFRA_REPORTING;
}
