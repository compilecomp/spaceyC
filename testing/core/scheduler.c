/*
 * testing/core/scheduler.c — the job graph
 * (architecture section 9; ct_internal.h contract).
 *
 * Two expansion passes over the registry: pass one counts jobs and
 * reverse edges exactly, pass two creates them. The reverse-edge
 * construction follows the ct_internal.h EDGE DIRECTION rule: an
 * edge for prerequisite P of job J is stored as target J on
 * dep_head[P]'s chain; completion decrements each dependent's
 * remaining count.
 *
 * The compare prerequisite rule (candidate + gcc only) is applied in
 * BOTH passes: pass one sizes the prerequisite arrays, pass two
 * fills them, so a graph never claims an edge it did not allocate.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include <stddef.h>

/* ---- selection helpers -------------------------------------------------- */

static bool ct_manifest_selected(const TestManifest *manifest,
                                 const CtConfig *config)
{
    if (config->category_filter != NULL &&
        !ct_cstr_equal(manifest->category == NULL ? ""
                                                  : manifest->category,
                       config->category_filter)) {
        return false;
    }
    if (config->test_filter != NULL &&
        !ct_cstr_equal(manifest->id == NULL ? "" : manifest->id,
                       config->test_filter)) {
        return false;
    }
    return true;
}

/*
 * Selected optimization levels for one manifest, in the manifest's
 * own order; the runner default is O0 then O2. only_opt restricts to
 * that single level when the manifest lists none, and to the
 * intersection (possibly empty) when it does.
 */
static size_t ct_selected_levels(const TestManifest *manifest,
                                 const CtConfig *config,
                                 OptimizationLevel out[OPT_COUNT])
{
    size_t n = 0u;
    size_t i;

    if (manifest->optimization_count == 0u) {
        if (config->only_opt != CT_OPT_ALL) {
            out[n++] = config->only_opt;
            return n;
        }
        out[n++] = OPT_O0;
        out[n++] = OPT_O2;
        return n;
    }
    for (i = 0u; i < manifest->optimization_count; ++i) {
        if (config->only_opt != CT_OPT_ALL &&
            manifest->optimization_levels[i] != config->only_opt) {
            continue;
        }
        out[n++] = manifest->optimization_levels[i];
    }
    return n;
}

/* True when compiler k's jobs gate the differential comparison. */
static bool ct_compare_gate(CompilerKind k)
{
    return k == COMPILER_CANDIDATE || k == COMPILER_GCC;
}

/* ---- expand --------------------------------------------------------------- */

bool ct_schedule_expand(CtSchedule *schedule, const CtRegistry *registry,
                        const CtConfig *config, bool force_differential,
                        void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    size_t job_total = 0u;
    size_t edge_total = 0u;
    size_t m;
    size_t next;
    OptimizationLevel levels[OPT_COUNT];

    if (schedule == NULL || registry == NULL || config == NULL ||
        ar == NULL) {
        return false;
    }
    ct_schedule_init(schedule);

    /* Pass 1: exact counts. */
    for (m = 0u; m < registry->count; ++m) {
        const TestManifest *manifest = &registry->items[m];
        size_t level_count;
        size_t compiles = 0u;
        size_t executes;
        size_t compare_prereqs = 0u;
        bool compare;

        if (!ct_manifest_selected(manifest, config)) {
            continue;
        }
        level_count = ct_selected_levels(manifest, config, levels);
        {
            size_t k;

            for (k = 0u; k < (size_t)COMPILER_CLANG + 1u; ++k) {
                if (config->compilers[k]) {
                    compiles += level_count;
                }
            }
        }
        executes = manifest->requires_runtime ? compiles : 0u;
        /*
         * Review board W4-R3 F1 (blocker): pass 1 must apply the
         * SAME gate rule as pass 2. A compare job exists exactly
         * when the manifest is differential (or force_differential)
         * AND at least one GATE compiler (candidate or gcc) is
         * enabled — counting it on any-enabled-compiler left
         * phantom zeroed slots when both gates were disabled
         * (ctest diff --with clang): 40 phantom jobs "compiling"
         * items[0], a guaranteed stall, and exit 3.
         */
        compare = (manifest->differential || force_differential) &&
                  level_count != 0u;
        if (compare) {
            size_t k;

            for (k = 0u; k < (size_t)COMPILER_CLANG + 1u; ++k) {
                if (config->compilers[k] && ct_compare_gate((CompilerKind)k)) {
                    compare_prereqs += level_count;
                    if (manifest->requires_runtime) {
                        compare_prereqs += level_count;
                    }
                }
            }
            /* The compare job exists exactly when it has
             * prerequisites (pass 2's gate_count rule). */
            compare = compare_prereqs != 0u;
        }
        job_total += compiles + executes + (compare ? 1u : 0u);
        edge_total += executes + compare_prereqs;
    }

    /* Allocation: one block each; WAITING (0) and zeroed remaining
     * need no extra init pass; dep_head needs the SIZE_MAX fill. */
    schedule->jobs = (TestJob *)sc_arena_alloc_zero(
        ar, job_total * sizeof(TestJob), (size_t)_Alignof(TestJob));
    schedule->state = (CtJobState *)sc_arena_alloc_zero(
        ar, job_total * sizeof(CtJobState),
        (size_t)_Alignof(CtJobState));
    schedule->remaining = (uint64_t *)sc_arena_alloc_zero(
        ar, job_total * sizeof(uint64_t), (size_t)_Alignof(uint64_t));
    schedule->doomed = (bool *)sc_arena_alloc_zero(
        ar, job_total * sizeof(bool), (size_t)1u);
    schedule->dep_head = (size_t *)sc_arena_alloc(
        ar, job_total * sizeof(size_t), (size_t)_Alignof(size_t));
    schedule->dep_edges = (size_t *)sc_arena_alloc_zero(
        ar, edge_total * sizeof(size_t), (size_t)_Alignof(size_t));
    schedule->dep_next = (size_t *)sc_arena_alloc_zero(
        ar, edge_total * sizeof(size_t), (size_t)_Alignof(size_t));
    if (schedule->dep_head != NULL) {
        size_t j;

        for (j = 0u; j < job_total; ++j) {
            schedule->dep_head[j] = SIZE_MAX;
        }
    }
    if (job_total != 0u &&
        (schedule->jobs == NULL || schedule->state == NULL ||
         schedule->remaining == NULL || schedule->doomed == NULL ||
         schedule->dep_head == NULL)) {
        return false;
    }
    if (edge_total != 0u &&
        (schedule->dep_edges == NULL || schedule->dep_next == NULL)) {
        return false;
    }
    schedule->count = job_total;
    schedule->dep_count = 0u;
    schedule->serial = config->jobs == 1u;
    schedule->worker_bound = config->jobs == 0u ? 1u : config->jobs;

    /* Pass 2: create the jobs and the prerequisite arrays. */
    next = 0u;
    for (m = 0u; m < registry->count; ++m) {
        const TestManifest *manifest = &registry->items[m];
        size_t level_count;
        size_t k;
        bool compare;
        /* Job ids of this test that gate the comparison. */
        uint64_t gates[3u * OPT_COUNT * 2u];
        size_t gate_count = 0u;

        if (!ct_manifest_selected(manifest, config)) {
            continue;
        }
        level_count = ct_selected_levels(manifest, config, levels);
        {
            size_t requested = 0u;
            size_t k2;

            for (k2 = 0u; k2 < (size_t)COMPILER_CLANG + 1u; ++k2) {
                if (config->compilers[k2]) {
                    ++requested;
                }
            }
            compare = (manifest->differential || force_differential) &&
                      level_count * requested != 0u;
        }

        for (k = 0u; k < (size_t)COMPILER_CLANG + 1u; ++k) {
            size_t l;

            if (!config->compilers[k]) {
                continue;
            }
            for (l = 0u; l < level_count; ++l) {
                TestJob *job = &schedule->jobs[next];

                job->job_id = (uint64_t)next;
                job->kind = JOB_COMPILE;
                job->manifest_index = m;
                job->compiler = (CompilerKind)k;
                job->optimization = levels[l];
                job->dependency_job_id = SC_JOB_NONE;
                job->prerequisites = NULL;
                job->prerequisite_count = 0u;
                ++next;
                if (!compare || ct_compare_gate((CompilerKind)k)) {
                    gates[gate_count++] = job->job_id;
                }

                if (manifest->requires_runtime) {
                    TestJob *exec_job = &schedule->jobs[next];
                    uint64_t *prereq = (uint64_t *)sc_arena_alloc(
                        ar, sizeof(uint64_t),
                        (size_t)_Alignof(uint64_t));

                    if (prereq == NULL) {
                        return false;
                    }
                    *prereq = job->job_id;
                    exec_job->job_id = (uint64_t)next;
                    exec_job->kind = JOB_EXECUTE;
                    exec_job->manifest_index = m;
                    exec_job->compiler = (CompilerKind)k;
                    exec_job->optimization = levels[l];
                    exec_job->dependency_job_id = job->job_id;
                    exec_job->prerequisites = prereq;
                    exec_job->prerequisite_count = 1u;
                    ++next;
                    if (!compare || ct_compare_gate((CompilerKind)k)) {
                        gates[gate_count++] = exec_job->job_id;
                    }
                }
            }
        }

        if (compare && gate_count != 0u) {
            TestJob *cmp = &schedule->jobs[next];
            uint64_t *prereqs = (uint64_t *)sc_arena_alloc(
                ar, gate_count * sizeof(uint64_t),
                (size_t)_Alignof(uint64_t));
            size_t p;

            if (prereqs == NULL) {
                return false;
            }
            for (p = 0u; p < gate_count; ++p) {
                prereqs[p] = gates[p];
            }
            cmp->job_id = (uint64_t)next;
            cmp->kind = JOB_COMPARE;
            cmp->manifest_index = m;
            cmp->compiler = COMPILER_CANDIDATE; /* nominal aggregate */
            cmp->optimization =
                level_count != 0u ? levels[0] : OPT_O0;
            cmp->dependency_job_id = SC_JOB_NONE;
            cmp->prerequisites = prereqs;
            cmp->prerequisite_count = gate_count;
            ++next;
        }
    }

    /* Reverse edges + initial readiness (the ct_internal.h rule:
     * edges LEAVE prerequisites and NAME dependents). */
    {
        size_t j;

        for (j = 0u; j < schedule->count; ++j) {
            const TestJob *job = &schedule->jobs[j];
            size_t p;

            schedule->remaining[j] =
                (uint64_t)job->prerequisite_count;
            for (p = 0u; p < job->prerequisite_count; ++p) {
                uint64_t prereq = job->prerequisites[p];
                size_t edge = schedule->dep_count;

                if (prereq >= (uint64_t)schedule->count) {
                    return false; /* corrupt graph: refuse */
                }
                schedule->dep_edges[edge] = j; /* the DEPENDENT */
                schedule->dep_next[edge] =
                    schedule->dep_head[(size_t)prereq];
                schedule->dep_head[(size_t)prereq] = edge;
                ++schedule->dep_count;
            }
            schedule->state[j] = job->prerequisite_count == 0u
                                     ? CT_JOB_READY
                                     : CT_JOB_WAITING;
        }
    }
    return true;
}

/* ---- lifecycle ------------------------------------------------------------ */

void ct_schedule_init(CtSchedule *schedule)
{
    if (schedule == NULL) {
        return;
    }
    schedule->jobs = NULL;
    schedule->count = 0u;
    schedule->state = NULL;
    schedule->remaining = NULL;
    schedule->doomed = NULL;
    schedule->dep_head = NULL;
    schedule->dep_edges = NULL;
    schedule->dep_next = NULL;
    schedule->dep_count = 0u;
    schedule->serial = false;
    schedule->worker_bound = 1u;
}

bool ct_schedule_pending(const CtSchedule *schedule)
{
    size_t j;

    if (schedule == NULL) {
        return false;
    }
    for (j = 0u; j < schedule->count; ++j) {
        if (schedule->state[j] != CT_JOB_DONE) {
            return true;
        }
    }
    return false;
}

TestJob *ct_schedule_acquire_ready(CtSchedule *schedule)
{
    size_t j;

    if (schedule == NULL) {
        return NULL;
    }
    for (j = 0u; j < schedule->count; ++j) {
        if (schedule->state[j] == CT_JOB_READY) {
            schedule->state[j] = CT_JOB_RUNNING;
            return &schedule->jobs[j];
        }
    }
    return NULL;
}

TestJob *ct_schedule_acquire_skip_ready(CtSchedule *schedule)
{
    size_t j;

    if (schedule == NULL) {
        return NULL;
    }
    for (j = 0u; j < schedule->count; ++j) {
        if (schedule->state[j] == CT_JOB_SKIP_READY) {
            schedule->state[j] = CT_JOB_RUNNING;
            return &schedule->jobs[j];
        }
    }
    return NULL;
}

void ct_schedule_complete(CtSchedule *schedule, uint64_t job_id,
                          bool success)
{
    size_t edge;

    if (schedule == NULL || job_id >= (uint64_t)schedule->count) {
        return;
    }
    if (schedule->state[job_id] != CT_JOB_RUNNING) {
        return; /* only an acquired job completes */
    }
    schedule->state[job_id] = CT_JOB_DONE;

    /* Release every dependent chained on this job's edge list. */
    for (edge = schedule->dep_head[job_id]; edge != SIZE_MAX;
         edge = schedule->dep_next[edge]) {
        size_t target = schedule->dep_edges[edge];

        if (schedule->remaining[target] != 0u) {
            --schedule->remaining[target];
        }
        if (!success) {
            schedule->doomed[target] = true;
        }
        if (schedule->remaining[target] == 0u &&
            schedule->state[target] == CT_JOB_WAITING) {
            schedule->state[target] = schedule->doomed[target]
                                         ? CT_JOB_SKIP_READY
                                         : CT_JOB_READY;
        }
    }
}
