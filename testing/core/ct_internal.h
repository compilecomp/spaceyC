#ifndef TESTING_CORE_CT_INTERNAL_H
#define TESTING_CORE_CT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "testing/include/ctest.h"
#include "testing/include/manifest.h"
#include "testing/include/test_types.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"

/*
 * testing/core/ct_internal.h — the orchestration core's shared
 * surface (wave 4; architecture sections 3, 8, 9, 10, 17). Not part
 * of testing/include: the frozen public contract lives there; this
 * header binds the core modules to each other and to the unit tests
 * (tests/unit/config_test.c, scheduler_test.c, reporting_test.c).
 *
 * Ownership model (documented once, enforced everywhere):
 *   - the HARNESS arena (ct_harness_arena) lives for the process;
 *     summary id/reason copies and everything a renderer reads after
 *     a run goes there;
 *   - the RUN arena lives for one runner_execute call; manifests,
 *     job graphs, and run-scoped strings go there;
 *   - strings inside TestManifest records are owned by whichever
 *     arena produced them; the registry copies nothing.
 *
 * No heap, no stdio, no OS headers in any consumer of this header.
 */

/*
 * The "no restriction" sentinel for CtConfig.only_opt: every
 * manifest-selected level runs. Any other value restricts to that
 * single level.
 */
#define CT_OPT_ALL ((OptimizationLevel)-1)

/* ------------------------------------------------------------------ */
/* Checked arithmetic                                                   */
/* ------------------------------------------------------------------ */

bool ct_checked_add_u64(uint64_t a, uint64_t b, uint64_t *out);
bool ct_checked_mul_u64(uint64_t a, uint64_t b, uint64_t *out);

/* ------------------------------------------------------------------ */
/* Buffer text helpers (renderers and message building)                 */
/* ------------------------------------------------------------------ */

bool ct_append_str(SC_Buffer *out, const char *text);
bool ct_append_char(SC_Buffer *out, char c);
bool ct_append_u64(SC_Buffer *out, uint64_t value);
bool ct_append_i64(SC_Buffer *out, int64_t value);

/* Arena copies; NULL on failure. */
char *ct_strdup(void *arena, const char *text);
char *ct_strndup(void *arena, const char *text, size_t length);

/* The process-lifetime harness arena (lazily initialized). */
SC_Arena *ct_harness_arena(void);

/* ------------------------------------------------------------------ */
/* Registry (testing/core/registry.c)                                   */
/* ------------------------------------------------------------------ */

/*
 * Fixed capacity: exceeding it is an infrastructure error surfaced
 * to the report, never a silent truncation. The bad_* fields carry
 * discovery-time manifest problems (the run records one INFRA_ERROR
 * entry per message and excludes the manifest).
 */
typedef struct {
    TestManifest *items;
    size_t count;
    size_t capacity;
    const char *const *bad_messages;
    size_t bad_count;
    void *arena;
} CtRegistry;

bool ct_registry_init(CtRegistry *registry, void *arena);
bool ct_registry_add(CtRegistry *registry, const TestManifest *manifest);
void ct_registry_sort(CtRegistry *registry);

/*
 * Fills the registry from the corpus: manifest_discover(root,
 * suite_filter) over config->repo_root, every malformed manifest
 * kept as a bad message (the runner records INFRA_ERROR entries).
 * Returns false when the root itself cannot be walked.
 */
bool ct_registry_discover(CtRegistry *registry, const CtConfig *config,
                          void *arena);

/* ------------------------------------------------------------------ */
/* Schedule (testing/core/scheduler.c)                                  */
/* ------------------------------------------------------------------ */

/*
 * The expanded job graph plus release bookkeeping, all in the run
 * arena. job_id == index into jobs (stable and unique by
 * construction). dep_head[j] chains the edges LEAVING job j through
 * dep_next; dep_edges names each edge's TARGET (the dependent).
 * remaining[j] counts outstanding prerequisites; doomed[j] latches
 * the first failed/skipped prerequisite so the dependent releases as
 * SKIP_READY instead of READY.
 *
 * EDGE DIRECTION (the wave 4 integration rule, pinned by the
 * scheduler unit tests): an edge for prerequisite P of job J is
 * stored as dep_edges[e] = J chained on dep_head[P]. Naming P as the
 * target makes completion decrement P's own remaining count and the
 * graph stalls forever.
 *
 * COMPARE PREREQUISITES (architecture section 11): the compare job
 * reads only the candidate and gcc observations, so only those
 * compile/execute jobs gate it; a requested-but-absent clang stays
 * in the graph as a visible SKIP without gating the differential.
 *
 * EXECUTION POLICY (wave 4 record): compile and compare jobs run
 * SEQUENTIALLY through the synchronous adapter interface; EXECUTE
 * jobs of generated programs will run through the process pool with
 * bounded concurrency when code generation arrives (M6).
 */
typedef enum {
    CT_JOB_WAITING = 0,   /* prerequisites outstanding */
    CT_JOB_READY,         /* every prerequisite succeeded */
    CT_JOB_SKIP_READY,    /* a prerequisite did not succeed */
    CT_JOB_RUNNING,       /* acquired, not yet completed */
    CT_JOB_DONE           /* terminal */
} CtJobState;

typedef struct {
    TestJob *jobs;
    size_t count;
    CtJobState *state;
    uint64_t *remaining;
    bool *doomed;
    size_t *dep_head;     /* SIZE_MAX: no edges leave the job */
    size_t *dep_edges;
    size_t *dep_next;
    size_t dep_count;
    bool serial;
    size_t worker_bound;
} CtSchedule;

void ct_schedule_init(CtSchedule *schedule);

/*
 * Expands every registry manifest into jobs under config: one
 * JOB_COMPILE per requested compiler per selected level (manifest
 * levels, else the {O0, O2} default, intersected with only_opt when
 * not CT_OPT_ALL); one JOB_EXECUTE chained to each compile job for
 * requires_runtime manifests; one JOB_COMPARE for differential
 * manifests (or every manifest when force_differential) gated only
 * by the candidate+gcc jobs of that test. category_filter and
 * test_filter SELECT manifests (a filtered-out manifest produces no
 * jobs at all). Returns false only on arena exhaustion.
 */
bool ct_schedule_expand(CtSchedule *schedule, const CtRegistry *registry,
                        const CtConfig *config, bool force_differential,
                        void *arena);

bool ct_schedule_pending(const CtSchedule *schedule);
TestJob *ct_schedule_acquire_ready(CtSchedule *schedule);
TestJob *ct_schedule_acquire_skip_ready(CtSchedule *schedule);
void ct_schedule_complete(CtSchedule *schedule, uint64_t job_id,
                          bool success);

/* ------------------------------------------------------------------ */
/* Summary and report (testing/reporting/summary.c + renderers)         */
/* ------------------------------------------------------------------ */

/*
 * One per-result detail entry (passes included; renderers filter by
 * status — the architecture forbids silent folding). Strings are
 * copies in the harness arena.
 */
typedef struct {
    const char *test_id;
    const char *reason;      /* skip reason or failure note; may be NULL */
    const char *failure_id;  /* may be NULL */
    TestStatus status;
    FailureClass failure_class;
    CompilerKind compiler;
    OptimizationLevel optimization;
} CtResultEntry;

typedef struct CtReport {
    RunSummary summary;      /* FIRST member: renderers upcast */
    uint64_t diff_compared;
    uint64_t diff_match;
    uint64_t diff_mismatch;
    uint64_t diff_unresolved;
    CtResultEntry *entries;
    size_t entry_count;
} CtReport;

/*
 * The fold state. entry_capacity_hint lives HERE, not in CtReport:
 * ct_summary_init MUST zero it explicitly (a stale nonzero capacity
 * from a reused stack slot makes the fold skip the first entries
 * growth and write through NULL entries — the wave 4 SEGV found by
 * the reporting suite).
 */
typedef struct {
    CtReport report;
    struct CtSummaryId {
        char *id;
        bool executed;
        bool any_pass;
        bool any_bad;
    } *ids;
    size_t id_count;
    size_t id_capacity;
    size_t entry_capacity_hint;
    void *arena;
} CtSummaryState;

void ct_summary_init(CtSummaryState *state, void *arena);
bool ct_summary_fold(CtSummaryState *state, const TestResult *result,
                     FailureClass klass);

/*
 * Applicable pass rate (architecture section 17): test-level —
 * tests_passed / (tests_passed + tests_failed). Ids whose results
 * are all skips are excluded (nothing applicable). Agreement-style
 * percentages are NEVER computed here.
 */
bool ct_summary_rate(const RunSummary *summary, uint64_t *numerator,
                     uint64_t *denominator);
bool ct_summary_append_rate(const RunSummary *summary, SC_Buffer *out);

/*
 * Renderers read the full report (summary + detail entries) and
 * write a buffer; they never print and never execute tests. The
 * wave 4 review signature change (review board W4-R3 F14): the
 * per-result entries are rendered — junit gains one testcase per
 * entry with unit-consistent attributes (job-level counts belong
 * to testcase attributes only; testsuite carries the test-level
 * totals), terminal lists failures/skips/unresolved with reasons.
 */
void render_terminal(const CtReport *report, SC_Buffer *out);
void render_json(const CtReport *report, SC_Buffer *out);
void render_junit(const CtReport *report, SC_Buffer *out);
void render_markdown(const CtReport *report, SC_Buffer *out);

/* Local cstr length (no <string.h> anywhere in testing/). */
size_t ct_cstr_len(const char *s);
bool ct_cstr_equal(const char *a, const char *b);
bool ct_cstr_contains(const char *haystack, const char *needle);

#endif
