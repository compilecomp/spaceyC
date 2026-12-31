/*
 * Scheduler unit tests (testing/core/scheduler.c; architecture
 * section 9; ct_internal.h contract).
 *
 * Small registries in a scratch arena; the graph is driven directly
 * — no process is spawned (the process layer has its own suite).
 *
 * The wave 4 integration history this suite pins: the compare job's
 * reverse edges once named the PREREQUISITE instead of the
 * DEPENDENT, so a differential graph stalled forever (the release
 * test here fails against that code); and compare prerequisites are
 * the candidate+gcc jobs only (an absent clang must not gate the
 * differential).
 */

#include "testing/core/ct_internal.h"

#include "scstd/arena.h"
#include "scstd/memory.h"
#include "test_harness.h"

#include <stddef.h>

static char sc_sched_empty_path[] = "";
static char sc_sched_c23[] = "c23";
static char sc_sched_unit[] = "unit";
static char sc_sched_id_one[] = "t.one";
static char sc_sched_id_diff[] = "t.diff";
static char sc_sched_id_rel[] = "t.rel";
static char sc_sched_id_cycle[] = "t.cycle";
static char sc_sched_id_serial[] = "t.serial";
static char sc_sched_id_hidden[] = "t.hidden";
static char sc_sched_other[] = "other";

static TestManifest make_manifest(char *id, bool differential,
                                  bool requires_runtime)
{
    TestManifest m;

    sc_memset(&m, 0, sizeof(m));
    m.id = id;
    m.source_path = sc_sched_empty_path;
    m.standard = sc_sched_c23;
    m.category = sc_sched_unit;
    m.kind = differential ? TEST_DIFFERENTIAL : TEST_COMPILE_PASS;
    m.optimization_count = 0u;
    m.timeout_ms = 1000u;
    m.requires_runtime = requires_runtime;
    m.differential = differential;
    m.xfail = false;
    return m;
}

static CtConfig make_config(bool candidate, bool gcc, bool clang)
{
    CtConfig config;

    sc_memset(&config, 0, sizeof(config));
    config.jobs = 1u;
    config.compilers[0] = candidate;
    config.compilers[1] = gcc;
    config.compilers[2] = clang;
    config.only_opt = CT_OPT_ALL;
    return config;
}

static void expand_counts_three_compilers(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, true);
    TestManifest m = make_manifest(sc_sched_id_one, false, false);

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    /* 3 compilers x 2 default levels = 6 compile jobs. */
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 6u);
    sc_arena_destroy(&arena);
}

static void compare_gates_candidate_and_gcc_only(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, true);
    TestManifest m = make_manifest(sc_sched_id_diff, true, false);
    size_t i;
    size_t compare_jobs = 0u;
    size_t compile_jobs = 0u;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    /* 6 compiles (3 compilers x 2 levels) + 1 compare. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 7u);
    for (i = 0u; i < schedule.count; ++i) {
        if (schedule.jobs[i].kind == JOB_COMPARE) {
            ++compare_jobs;
            /* Candidate + gcc compiles only: 2 compilers x 2 levels
             * = 4 prerequisites (clang stays a visible job without
             * gating the differential). */
            SC_TEST_ASSERT_EQ_U64(
                (uint64_t)schedule.jobs[i].prerequisite_count, 4u);
        } else {
            ++compile_jobs;
        }
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)compare_jobs, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)compile_jobs, 6u);
    sc_arena_destroy(&arena);
}

static void release_unblocks_dependent(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, false);
    TestManifest m = make_manifest(sc_sched_id_rel, true, false);
    TestJob *compare = NULL;
    size_t i;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    for (i = 0u; i < schedule.count; ++i) {
        if (schedule.jobs[i].kind == JOB_COMPARE) {
            compare = &schedule.jobs[i];
        }
    }
    SC_TEST_ASSERT(compare != NULL);
    SC_TEST_ASSERT(schedule.state[compare->job_id] == CT_JOB_WAITING);
    /* Complete every compile successfully: the compare RELEASES
     * (fails — stalls forever — against the pre-fix edge code). */
    for (i = 0u; i < schedule.count; ++i) {
        if (schedule.jobs[i].kind == JOB_COMPILE) {
            schedule.state[i] = CT_JOB_RUNNING;
            ct_schedule_complete(&schedule, schedule.jobs[i].job_id,
                                 true);
        }
    }
    SC_TEST_ASSERT(schedule.state[compare->job_id] == CT_JOB_READY);

    /* A failed prerequisite releases the dependent as SKIP_READY. */
    {
        CtSchedule second;

        SC_TEST_ASSERT(ct_schedule_expand(&second, &registry, &config,
                                          false, &arena));
        for (i = 0u; i < second.count; ++i) {
            if (second.jobs[i].kind == JOB_COMPILE) {
                second.state[i] = CT_JOB_RUNNING;
                ct_schedule_complete(&second, second.jobs[i].job_id,
                                     i == 0u ? false : true);
            }
        }
        for (i = 0u; i < second.count; ++i) {
            if (second.jobs[i].kind == JOB_COMPARE) {
                SC_TEST_ASSERT(second.state[i] == CT_JOB_SKIP_READY);
            }
        }
    }
    sc_arena_destroy(&arena);
}

static void pending_acquire_cycle(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, false, false);
    TestManifest m = make_manifest(sc_sched_id_cycle, false, false);
    TestJob *job;
    size_t completed = 0u;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 2u); /* O0 + O2 */
    while (ct_schedule_pending(&schedule)) {
        job = ct_schedule_acquire_ready(&schedule);
        SC_TEST_ASSERT(job != NULL);
        ct_schedule_complete(&schedule, job->job_id, true);
        ++completed;
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)completed, 2u);
    /* Completing a DONE job again changes nothing. */
    ct_schedule_complete(&schedule, 0u, true);
    SC_TEST_ASSERT(!ct_schedule_pending(&schedule));
    sc_arena_destroy(&arena);
}

static void serial_flag_and_bounds(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, false, false);
    TestManifest m = make_manifest(sc_sched_id_serial, false, false);

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    SC_TEST_ASSERT(schedule.serial); /* jobs == 1 */
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.worker_bound, 1u);
    sc_arena_destroy(&arena);
}

static void filtered_manifest_yields_no_jobs(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, true);
    TestManifest m = make_manifest(sc_sched_id_hidden, false, false);

    config.category_filter = sc_sched_other;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 0u);
    SC_TEST_ASSERT(!ct_schedule_pending(&schedule));
    sc_arena_destroy(&arena);
}
/* ---- review board W4-R3 F1/F15 regressions --------------------------- */

/*
 * The blocker: with BOTH gate compilers (candidate, gcc) disabled a
 * differential manifest must produce compile jobs and NO compare job
 * — pass 1 previously counted a compare pass 2 never created,
 * leaving phantom zeroed READY slots that stalled the run and
 * executed items[0] under foreign test ids.
 */
static void review_both_gates_disabled_no_phantom_compare(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(false, false, true);
    TestManifest m = make_manifest(sc_sched_id_diff, true, false);
    size_t i;
    size_t compare_jobs = 0u;
    size_t compile_jobs = 0u;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    /* clang-only: 1 compiler x 2 levels = 2 compiles, 0 compares,
     * and count matches the CRE ated jobs exactly. */
    for (i = 0u; i < schedule.count; ++i) {
        if (schedule.jobs[i].kind == JOB_COMPARE) {
            ++compare_jobs;
        } else {
            ++compile_jobs;
        }
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)compare_jobs, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)compile_jobs, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 2u);
    /* The whole graph drains with no stall. */
    while (ct_schedule_pending(&schedule)) {
        TestJob *job = ct_schedule_acquire_ready(&schedule);

        SC_TEST_ASSERT(job != NULL); /* no phantom, no stall */
        ct_schedule_complete(&schedule, job->job_id, true);
    }
    sc_arena_destroy(&arena);
}

/* force_differential compares EVERY selected manifest (gated on the
 * enabled gate compilers). */
static void review_force_differential_every_test(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, false);
    TestManifest one = make_manifest(sc_sched_id_one, false, false);
    TestManifest diff = make_manifest(sc_sched_id_diff, true, false);
    size_t i;
    size_t compare_jobs = 0u;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &one));
    SC_TEST_ASSERT(ct_registry_add(&registry, &diff));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      true, &arena));
    for (i = 0u; i < schedule.count; ++i) {
        if (schedule.jobs[i].kind == JOB_COMPARE) {
            ++compare_jobs;
            /* Candidate+gcc only: 2 compilers x 2 levels = 4 gates. */
            SC_TEST_ASSERT_EQ_U64(
                (uint64_t)schedule.jobs[i].prerequisite_count, 4u);
        }
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)compare_jobs, 2u);
    sc_arena_destroy(&arena);
}

/* requires_runtime chains EXECUTE jobs onto their compiles (one
 * dependency each) and the compare gates include them. */
static void review_execute_chain_counts(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, true, false);
    TestManifest m = make_manifest(sc_sched_id_rel, true, true);
    size_t compiles = 0u;
    size_t executes = 0u;
    size_t compares = 0u;
    size_t i;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    for (i = 0u; i < schedule.count; ++i) {
        switch (schedule.jobs[i].kind) {
        case JOB_COMPILE:
            ++compiles;
            break;
        case JOB_EXECUTE:
            ++executes;
            SC_TEST_ASSERT_EQ_U64(
                (uint64_t)schedule.jobs[i].prerequisite_count, 1u);
            break;
        default:
            ++compares;
            /* gates = candidate+gcc compiles AND executes = 8. */
            SC_TEST_ASSERT_EQ_U64(
                (uint64_t)schedule.jobs[i].prerequisite_count, 8u);
            break;
        }
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)compiles, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)executes, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)compares, 1u);
    sc_arena_destroy(&arena);
}

/* --opt intersecting a manifest's explicit levels: only the shared
 * level produces jobs. */
static char sc_sched_opt1[] = "O1";

static void review_opt_intersection(void)
{
    SC_Arena arena;
    CtRegistry registry;
    CtSchedule schedule;
    CtConfig config = make_config(true, false, false);
    TestManifest m = make_manifest(sc_sched_id_one, false, false);

    m.optimization_count = 1u;
    m.optimization_levels[0] = OPT_O1;
    config.only_opt = OPT_O1;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(ct_registry_init(&registry, &arena));
    SC_TEST_ASSERT(ct_registry_add(&registry, &m));
    SC_TEST_ASSERT(ct_schedule_expand(&schedule, &registry, &config,
                                      false, &arena));
    /* 1 compiler x the 1 shared level. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)schedule.count, 1u);
    SC_TEST_ASSERT(schedule.jobs[0].optimization == OPT_O1);
    (void)sc_sched_opt1;
    sc_arena_destroy(&arena);
}



const SC_Test sc_scheduler_test_table[] = {
    {"scheduler/review_both_gates_disabled",
     review_both_gates_disabled_no_phantom_compare},
    {"scheduler/review_force_differential", review_force_differential_every_test},
    {"scheduler/review_execute_chain", review_execute_chain_counts},
    {"scheduler/review_opt_intersection", review_opt_intersection},
    {"scheduler/expand_three_compilers", expand_counts_three_compilers},
    {"scheduler/compare_gates_candidate_gcc_only",
     compare_gates_candidate_and_gcc_only},
    {"scheduler/release_unblocks_dependent", release_unblocks_dependent},
    {"scheduler/pending_acquire_cycle", pending_acquire_cycle},
    {"scheduler/serial_flag", serial_flag_and_bounds},
    {"scheduler/filtered_no_jobs", filtered_manifest_yields_no_jobs},
};

const size_t sc_scheduler_test_table_count =
    sizeof(sc_scheduler_test_table) / sizeof(sc_scheduler_test_table[0]);
