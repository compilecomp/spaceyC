#ifndef TESTING_TEST_TYPES_H
#define TESTING_TEST_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Shared data model (c23-compiler-testing-architecture.md section 4).
 *
 * Ownership rules for the whole framework: strings and buffers are
 * either borrowed (the field documents the owner) or copied into the
 * harness arena that outlives them. Process and compile results own
 * their captured output through the per job arena; every result is
 * destroyed by its owner before that arena is rewound. Compiler
 * process status and compiled program status are separate facts and
 * never share a field.
 */

typedef enum {
    TEST_COMPILE_PASS,   /* translation must succeed */
    TEST_COMPILE_FAIL,   /* translation must be rejected */
    TEST_COMPILE_DIAGNOSTIC, /* diagnostics satisfy stated checks */
    TEST_COMPILE_RUN,    /* translate, link nothing, run, compare exit */
    TEST_DIFFERENTIAL,   /* compare eligible compilers/levels */
    TEST_FUZZ,           /* generated input enters this pipeline */
    TEST_REGRESSION      /* previously recorded behavior stays fixed */
} TestKind;

typedef enum {
    TEST_STATUS_PASS,
    TEST_STATUS_FAIL,
    TEST_STATUS_SKIP,       /* recorded with a reason, never silent */
    TEST_STATUS_XFAIL,      /* expected failure (owner/reason kept) */
    TEST_STATUS_XPASS,      /* unexpected pass of an expected failure */
    TEST_STATUS_UNRESOLVED, /* differential or oracle inconclusive */
    TEST_STATUS_TIMEOUT,
    TEST_STATUS_CRASH,
    TEST_STATUS_INFRA_ERROR
} TestStatus;

typedef enum {
    COMPILER_CANDIDATE,
    COMPILER_GCC,
    COMPILER_CLANG
} CompilerKind;

typedef enum {
    OPT_O0 = 0,
    OPT_O1,
    OPT_O2,
    OPT_O3,
    OPT_OS,
    OPT_COUNT
} OptimizationLevel;

/* Text names for reports, indexed by enum value. */
const char *test_kind_name(TestKind kind);
const char *test_status_name(TestStatus status);
const char *compiler_kind_name(CompilerKind kind);
const char *optimization_level_name(OptimizationLevel level);

/* Parse helpers; return false when the spelling matches no value. */
bool test_kind_parse(const char *spelling, size_t length, TestKind *out);
bool test_status_parse(const char *spelling, size_t length,
                       TestStatus *out);
bool compiler_kind_parse(const char *spelling, size_t length,
                         CompilerKind *out);
bool optimization_level_parse(const char *spelling, size_t length,
                              OptimizationLevel *out);

/*
 * Normalized test definition (from a manifest or a generator).
 * All strings are borrowed from the manifest/generator arena.
 */
typedef struct {
    const char *id;
    const char *source_path;  /* file to feed compilers; for
                                 preprocessing tests the .c source */
    const char *category;     /* dotted category, e.g. "preprocessing" */
    const char *standard;     /* e.g. "c23" */
    TestKind kind;
    uint64_t timeout_ms;      /* per process (compile and run) */
    bool requires_runtime;    /* needs an executable runner (M6+) */
    bool requires_differential;
    bool xfail;               /* expected failure; owner/reason kept */
    const char *xfail_reason; /* required when xfail is true */
} TestCase;

/*
 * One executed process record. stdout_data/stderr_data are owned by
 * the result and destroyed by process_output_destroy (process.h).
 */
typedef struct {
    int exit_code;
    int signal_number;
    bool exited;
    bool timed_out;
    bool output_truncated;
    char *stdout_data;
    size_t stdout_size;
    char *stderr_data;
    size_t stderr_size;
} ProcessResult;

/*
 * Result of one job (a test in one compiler/level configuration).
 * failure_id is borrowed from the failure store; NULL when none.
 */
typedef struct {
    const char *test_id;
    CompilerKind compiler;
    OptimizationLevel optimization;
    TestStatus status;
    int compiler_exit_code;  /* the compiler process itself */
    int program_exit_code;   /* the compiled program, or 0 */
    uint64_t duration_ms;
    const char *failure_id;
    const char *skip_reason; /* required when status is SKIP */
} TestResult;

/* Failure classification namespaces (architecture section 13). */
typedef enum {
    FAIL_CLASS_NONE = 0,
    /* compiler failures */
    FAIL_FRONTEND,
    FAIL_DIAGNOSTIC,
    FAIL_SEMANTIC,
    FAIL_CODEGEN,
    FAIL_OPTIMIZER,
    FAIL_RUNTIME,
    /* infrastructure failures */
    FAIL_INFRA_PROCESS,
    FAIL_INFRA_WORKSPACE,
    FAIL_INFRA_SCHEDULER,
    FAIL_INFRA_MANIFEST,
    FAIL_INFRA_STORAGE,
    FAIL_INFRA_REPORTING
} FailureClass;

const char *failure_class_name(FailureClass klass);
bool failure_class_parse(const char *spelling, size_t length,
                         FailureClass *out);
bool failure_class_is_infrastructure(FailureClass klass);

/*
 * Oracle decision for differential comparisons (architecture
 * section 11). A mismatch is evidence, never an automatically
 * confirmed defect.
 */
typedef enum {
    ORACLE_MATCH,
    ORACLE_MISMATCH,
    ORACLE_INCONCLUSIVE,
    ORACLE_INVALID_TEST
} OracleDecision;

#endif
