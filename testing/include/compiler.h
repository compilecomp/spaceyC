#ifndef TESTING_COMPILER_H
#define TESTING_COMPILER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"

/*
 * Compiler adapter interface (c23-compiler-testing-architecture.md
 * section 5).
 *
 * The runner deals in normalized CompileRequests; each adapter owns
 * its compiler's argument vector and never interpolates paths into a
 * shell string. Adapters record the resolved executable path and
 * version, keep compiler specific flags in adapter configuration,
 * and preserve the complete argument vector for run metadata.
 * `-O2` names a requested configuration; it never proves equivalent
 * internal transformations across compilers.
 */

typedef struct Compiler Compiler;

typedef struct {
    const char *source_path;    /* borrowed */
    const char *output_path;    /* borrowed; NULL: syntax-only style */
    const char *standard_mode;  /* e.g. "c23"; borrowed */
    OptimizationLevel optimization;
    bool warnings_as_errors;
    bool preprocess_only;       /* run the -E mode when supported */
    const char *const *extra_args; /* compiler specific extras,
                                       borrowed, NULL terminated or
                                       extra_count entries */
    size_t extra_count;
    /*
     * Wave 4 review extension: the per-test process deadline from
     * the manifest (architecture sections 7 and 9; review board
     * W4-R3 F3: the field was validated but never applied). 0
     * selects the adapter default (CTEST_COMPILE_TIMEOUT_MS clamped
     * to [1s, 600s], default 30s).
     */
    uint64_t timeout_ms;
} CompileRequest;

typedef struct {
    bool success;
    int exit_code;
    char *stdout_data;   /* owned; freed by compiler_result_destroy */
    size_t stdout_size;
    char *stderr_data;   /* owned */
    size_t stderr_size;
    uint64_t duration_ms;
    bool timed_out;
    bool crashed;        /* terminated by a signal */
    bool output_truncated;
    /*
     * Wave 4 review extension: the spawn errno when the executable
     * could not be launched at all (0: launched). A compiler binary
     * deleted after the construction-time probe must stay
     * distinguishable from a compile that failed (review board
     * W4-R2 F14): the runner classifies spawn errors as
     * infrastructure, never as compiler outcomes.
     */
    int spawn_error;
} CompileResult;

typedef struct {
    const char *name;           /* e.g. "candidate", "gcc-14" */
    const char *executable_path; /* resolved, or NULL when absent */
    const char *version_string; /* first line of --version, or NULL */
    CompilerKind kind;
    bool available;             /* false: adapter absent or exe missing;
                                   jobs are SKIPped with this reason */
    const char *unavailable_reason; /* required when !available */
} CompilerInfo;

typedef struct {
    CompileResult (*compile)(Compiler *self, const CompileRequest *request);
    CompilerInfo (*get_info)(Compiler *self);
    void (*destroy)(Compiler *self);
} CompilerOps;

struct Compiler {
    const CompilerOps *ops;
    void *implementation;
};

CompileResult compiler_compile(Compiler *compiler,
                               const CompileRequest *request);
CompilerInfo compiler_get_info(Compiler *compiler);
void compiler_destroy(Compiler *compiler);

/* Frees the owned output buffers and zeroes the result. */
void compiler_result_destroy(CompileResult *result);

/*
 * Adapter constructors. Each resolves its executable from the
 * configured override (environment CTEST_CC / CTEST_GCC /
 * CTEST_CLANG) or the PATH default, records the version string, and
 * reports available = false with a reason when the tool is missing;
 * construction itself never fails for a missing compiler.
 *
 * candidate: build/spaceyc. The candidate is driven in the modes the
 * current milestone implements: preprocess_only maps to -E, otherwise
 * -fsyntax-only. Compilation to objects is requested through
 * output_path only when the candidate milestone provides it (M6+);
 * until then output_path is ignored with an explicit skip reason at
 * the runner level, not silently.
 *
 * gcc: "gcc" (override with CTEST_GCC). Standard mode -std=c23,
 * optimization -O<level>, -Werror only when requested, plus
 * -fno-diagnostics-color for deterministic capture.
 *
 * clang: "clang" (override with CTEST_CLANG). Same normalized flags
 * as gcc. On hosts without clang the adapter reports unavailable.
 */
Compiler *compiler_candidate_create(void);
Compiler *compiler_gcc_create(void);
Compiler *compiler_clang_create(void);

/*
 * Renders the exact argument vector a compile call would use into a
 * newline separated buffer (the metadata record; architecture
 * section 5). Writes at most capacity bytes and returns the full
 * needed length. Used by run metadata and self tests; never executes
 * anything.
 */
size_t compiler_describe_argv(Compiler *compiler,
                              const CompileRequest *request,
                              char *buffer, size_t capacity);

#endif
