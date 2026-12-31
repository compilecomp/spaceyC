#ifndef TESTING_MANIFEST_H
#define TESTING_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"

/*
 * Test manifests and corpus metadata
 * (c23-compiler-testing-architecture.md section 7).
 *
 * A .ctest manifest is a small declarative INI style file:
 *
 *   id = c23.preproc.define.object
 *   standard = c23
 *   category = preprocessing
 *   kind = compile_pass
 *   source = basic.c
 *   expected_compile = success | failure
 *   expected_exit = 0
 *   optimization = O0,O2,O3
 *   differential = true
 *   requires_runtime = false
 *   timeout_ms = 10000
 *   xfail = false
 *   xfail_reason = owner: reason text
 *   tags = pp,macro
 *
 * Rules: `key = value` lines only; `#` starts a comment to end of
 * line; keys are unique (a duplicate is an error); values are
 * trimmed; unknown keys are errors (the manifest is not a scripting
 * language); booleans are true/false; optimization is a comma list
 * of levels; requires_runtime defaults false; differential defaults
 * false; timeout_ms defaults 10000. id and source are required.
 * kind is one of compile_pass, compile_fail, diagnostic, compile_run,
 * differential, fuzz, regression. The manifest documents, it never
 * computes.
 *
 * All strings of a parsed manifest are owned by the caller supplied
 * arena; the manifest owns nothing itself.
 */

typedef struct {
    char *id;
    char *source_path;    /* resolved relative to the manifest file */
    char *category;
    char *standard;       /* default "c23" */
    TestKind kind;
    OptimizationLevel optimization_levels[OPT_COUNT];
    size_t optimization_count;   /* 0: runner default O0,O2 */
    bool expected_compile_success; /* expected_compile parsed */
    bool has_expected_compile;
    int expected_program_exit;
    bool has_expected_exit;
    uint64_t timeout_ms;
    bool requires_runtime;
    bool differential;
    bool xfail;
    char *xfail_reason;
    char *tags;                 /* raw comma separated list */
} TestManifest;

typedef enum {
    MANIFEST_OK = 0,
    MANIFEST_E_IO,          /* file unreadable */
    MANIFEST_E_SYNTAX,      /* bad line, duplicate key, bad value */
    MANIFEST_E_MISSING,     /* required key absent (id, source) */
    MANIFEST_E_CONFLICT     /* contradictory values (e.g. xfail
                               without reason) */
} ManifestStatus;

const char *manifest_status_name(ManifestStatus status);

/*
 * Parses one manifest file. manifest_path is the .ctest file; source
 * paths inside resolve against its directory. Every diagnostic is
 * returned through status + message_out (arena owned by the caller),
 * never printed. A failed parse leaves a zeroed manifest.
 */
ManifestStatus manifest_load(const char *manifest_path,
                             TestManifest *manifest_out,
                             const char **message_out,
                             void *arena);

/* Releases manifest strings (arena rewind is the normal path). */
void manifest_destroy(TestManifest *manifest);

/*
 * Discovery (architecture section 3): walks one root directory,
 * parses every *.ctest under it, and appends the manifests to an
 * array grown in the arena. Returns false only on I/O errors of the
 * root itself; a malformed manifest is reported through bad_out
 * (count) and its error message list (arena) and is skipped, because
 * discovery must continue. suite_name (may be NULL) becomes the
 * filter: only testing/suites/<suite_name> is walked when given.
 */
typedef struct {
    char **messages;       /* arena; one per bad manifest */
    size_t count;
} DiscoveryErrors;

bool manifest_discover(const char *root_dir, const char *suite_filter,
                       TestManifest **manifests_out, size_t *count_out,
                       DiscoveryErrors *bad_out, void *arena);

/*
 * Import provenance (architecture section 7): reads an
 * import.properties file (upstream_repository, upstream_revision,
 * upstream_license, import_date, local_patches) and returns the raw
 * file contents arena copied; NULL when absent. The caller records
 * it in run metadata; imported corpora stay distinguishable from
 * local suites.
 */
const char *manifest_import_provenance(const char *directory,
                                       void *arena);

#endif
