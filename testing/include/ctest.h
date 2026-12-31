#ifndef TESTING_CTEST_H
#define TESTING_CTEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"
#include "manifest.h"

/*
 * Test orchestration contract
 * (c23-compiler-testing-architecture.md sections 3, 8, 9, 10, 11,
 * 16, 17, 18).
 *
 * A test is a description (TestManifest); a job is one concrete
 * action (compile with one compiler at one level, execute one
 * produced binary, compare one configuration). The scheduler runs
 * ready jobs with bounded concurrency through the process pool,
 * honors dependencies (an execution job waits for its compile job;
 * a compare job waits for every compile/execute it reads), and
 * records every result. The runner owns the lifecycle below; the
 * reporter only reads stored results and never executes tests
 * (architecture section 3).
 */

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

typedef enum {
    CT_COMMAND_NONE = 0,
    CT_COMMAND_LIST,       /* ctest list [filters] */
    CT_COMMAND_DISCOVER,   /* ctest discover [paths] */
    CT_COMMAND_RUN,        /* ctest run --suite <name> */
    CT_COMMAND_DIFF,       /* ctest diff --suite <name> */
    CT_COMMAND_FUZZ,       /* ctest fuzz --generator <name> */
    CT_COMMAND_REPLAY,     /* ctest replay --failure <id> */
    CT_COMMAND_REDUCE,     /* ctest reduce --failure <id> */
    CT_COMMAND_REPORT      /* ctest report --format <fmt> */
} CtCommand;

typedef enum {
    CT_REPORT_TERMINAL = 0,
    CT_REPORT_JSON,
    CT_REPORT_JUNIT,
    CT_REPORT_MARKDOWN
} CtReportFormat;

typedef struct {
    CtCommand command;
    const char *suite_filter;     /* NULL: all */
    const char *category_filter;  /* NULL: all; exact match */
    const char *test_filter;      /* NULL: all; exact id match */
    const char *generator;        /* fuzz command */
    uint64_t fuzz_iterations;     /* default 100 */
    uint64_t fuzz_seed;           /* UINT64_MAX (the unset default):
                                     epoch derived at use; any other
                                     value INCLUDING 0 is honored as
                                     the explicit campaign seed
                                     (review board W4-R4 F11: seed 0
                                     is deterministic for the in-tree
                                     generators and must be
                                     requestable) */
    const char *failure_id;       /* replay/reduce */
    CtReportFormat report_format;
    size_t jobs;                  /* worker bound; default 4; 1 = serial
                                     debug mode */
    uint64_t default_timeout_ms;  /* default 10000 */
    const char *artifacts_root;   /* default "artifacts" */
    const char *repo_root;        /* default "." (suite discovery) */
    bool compilers[3];            /* candidate/gcc/clang requested; all
                                     default true; absent ones skip */
    OptimizationLevel only_opt;   /* -1: all requested by manifests;
                                     else restrict to this level */
} CtConfig;

/*
 * Parses argv (the arguments after the program name, argc may be 0).
 * Returns: 0 parsed; 2 usage error (message written to usage_out,
 * arena/buffer owned by the caller, exit code 2 per section 16).
 * Never prints.
 */
int config_load(int argc, char **argv, CtConfig *config_out,
                char **usage_out, void *arena);

/* ------------------------------------------------------------------ */
/* Jobs and the scheduler                                              */
/* ------------------------------------------------------------------ */

typedef enum {
    JOB_COMPILE = 0,
    JOB_EXECUTE,
    JOB_COMPARE
} JobKind;

/*
 * One concrete job. dependency_job_id links a chain
 * compile -> execute -> compare; SC_JOB_NONE marks a ready job.
 * Multiple prerequisites (a compare reading three compilers) are
 * chained through prerequisite_count/prerequisites (arena array).
 */
#define SC_JOB_NONE UINT64_MAX

typedef struct {
    uint64_t job_id;
    JobKind kind;
    size_t manifest_index;      /* index into the runner's manifests */
    CompilerKind compiler;
    OptimizationLevel optimization;
    uint64_t dependency_job_id; /* SC_JOB_NONE or the single producer */
    const uint64_t *prerequisites; /* arena array or NULL */
    size_t prerequisite_count;
} TestJob;

/* ------------------------------------------------------------------ */
/* Runner                                                              */
/* ------------------------------------------------------------------ */

/*
 * Run summary (architecture section 17). Tests executed and jobs are
 * reported separately; applicable pass rate divides passes by
 * eligible tests only; skips are visible with reasons; unresolved
 * results are never silently folded into passes.
 */
typedef struct {
    size_t tests_total;
    size_t tests_executed;
    /*
     * Test-level verdict counts (wave 4 extension, recorded here):
     * tests_passed counts distinct ids whose results include a PASS
     * and no FAIL, XPASS, CRASH, or TIMEOUT; tests_failed counts
     * distinct ids with at least one such bad result. The applicable
     * pass rate is tests_passed / (tests_passed + tests_failed); ids
     * whose results are all skips are excluded (nothing applicable).
     */
    size_t tests_passed;
    size_t tests_failed;
    size_t jobs_executed;
    size_t passed;
    size_t failed;
    size_t skipped;
    size_t xfailed;
    size_t xpassed;
    size_t unresolved;
    size_t timeouts;
    size_t crashes;
    size_t infra_errors;
} RunSummary;

/*
 * Executes the pipeline for the discovered manifests under config:
 * discover, validate, expand to jobs, schedule with bounded
 * concurrency, capture, classify, persist, and summarize. Appends
 * every job record to the result store. Fills summary_out.
 *
 * Exit code mapping (architecture section 16): 0 all applicable
 * tests passed; 1 one or more failures (including XPASS); 3 harness
 * infrastructure failure (workspace, storage, scheduler); 4
 * unresolved results present. The command layer adds: 2 for usage
 * errors before any run.
 */
/* File-scope tag declaration: a tag first mentioned inside a
 * prototype has prototype scope (a distinct type from every later
 * definition — the classic trap); declaring it here makes
 * struct CtReport one type across the declaration and the
 * definition in testing/core/ct_internal.h. */
struct CtReport;

/*
 * report_out (optional, wave 4 review extension): receives the full
 * report the run folded — summary plus the per-result detail entries
 * (ids, reasons, failure ids, classes; strings owned by the harness
 * arena, valid for the process lifetime) and the differential
 * agreement counts. The renderers read this; summary_out alone
 * carries no detail data.
 */
int runner_execute(const CtConfig *config, RunSummary *summary_out,
                   struct CtReport *report_out);

/*
 * The differential engine (architecture section 11), exposed for
 * self tests. Compares two captured -E outputs after normalization
 * (drop GCC linemarkers `# <n> "file"`, then re-lex to a canonical
 * token stream: one token per line — see testing/differential/
 * oracle.h) and returns the oracle decision. compare never treats a reference
 * compiler as an infallible oracle: a mismatch is ORACLE_MISMATCH,
 * and eligibility flags are supplied by the manifest.
 */
typedef struct {
    const char *candidate_output;   /* borrowed */
    size_t candidate_size;
    const char *reference_output;   /* borrowed */
    size_t reference_size;
} DiffInputs;

OracleDecision diff_compare_preprocessed(const DiffInputs *inputs);
OracleDecision diff_compare_exit_codes(int candidate, int reference);
OracleDecision diff_compare_stdout(const DiffInputs *inputs);

#endif
