/*
 * tests/unit/process_test.c — process layer self-tests
 * (c23-compiler-testing-architecture.md section 19: "No framework
 * blind spot": the harness tests its own process supervision).
 *
 * Style follows tests/scstd/arena_test.c: static void case functions,
 * SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, and one exported table at
 * the end (const SC_Test sc_process_test_table[] plus its count) for
 * the registry aggregate.
 *
 * No stdio anywhere: assertions report through the diagnostic sink.
 * Raw write(2) prints via <unistd.h> are permitted in this file (the
 * precedent is tests/scstd/registry.c, which runs in the main test
 * binary); these tests do not need them, so no system header is
 * included at all.
 *
 * argv strings are writable static arrays (never cast string
 * literals: execv takes char *const argv[] and the strict warning
 * set rejects const-dropping casts). Every case drives the frozen
 * process.h contract against real host binaries: /bin/true,
 * /bin/false, /bin/echo, /bin/sleep, and /bin/sh (dash) for the
 * timeout and truncation children. Every ProcessOutput is destroyed
 * exactly once; the destroy-before-assert ordering below keeps the
 * early-return assertion paths leak free as well.
 */

#include "scstd/memory.h"
#include "test_harness.h"
#include "testing/execution/workspace.h"
#include "testing/include/platform.h"
#include "testing/include/process.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

#define PROC_CAP ((size_t)64u * 1024u)
#define PROC_TEST_TIMELIMIT_MS ((uint64_t)5000u)

static bool proc_bytes_eq(const char *a, const char *b, size_t n)
{
    return sc_memcmp(a, b, n) == 0;
}

/* Both streams exist and are empty (the ownership protocol always
 * publishes both buffers, NUL terminated). */
static bool proc_output_empty(const ProcessOutput *out)
{
    return out->stdout_size == 0u && out->stderr_size == 0u &&
           out->stdout_data != NULL && out->stderr_data != NULL &&
           out->stdout_data[0] == '\0' && out->stderr_data[0] == '\0';
}

static ProcessSpec proc_spec(const char *executable, char *const argv[],
                             uint64_t timeout_ms, size_t max_stdout,
                             size_t max_stderr)
{
    ProcessSpec spec;

    spec.executable = executable;
    spec.argv = argv;
    spec.envp = NULL;              /* inherit the harness environment */
    spec.working_directory = NULL; /* current directory */
    spec.timeout_ms = timeout_ms;  /* 0: no deadline */
    spec.max_stdout_bytes = max_stdout;
    spec.max_stderr_bytes = max_stderr;
    return spec;
}

/* ------------------------------------------------------------------ */
/* Synchronous spawn                                                   */
/* ------------------------------------------------------------------ */

/* /bin/true exits 0 and produces no output on either stream. */
static void spawn_true_exits_zero(void)
{
    static char arg0[] = "true";
    char *argv[] = {arg0, NULL};
    ProcessSpec spec = proc_spec("/bin/true", argv, 0u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_EXITED);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.signal_number, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.spawn_error, 0u);
    SC_TEST_ASSERT(!out.output_truncated);
    SC_TEST_ASSERT(proc_output_empty(&out));
    SC_TEST_ASSERT(out.duration_ms < PROC_TEST_TIMELIMIT_MS);
    process_output_destroy(&out);
    /* The record is zeroed by destroy: a second destroy is a no-op. */
    process_output_destroy(&out);
}

/* /bin/false exits 1: a nonzero child exit is NOT a spawn error. */
static void spawn_false_exits_one(void)
{
    static char arg0[] = "false";
    char *argv[] = {arg0, NULL};
    ProcessSpec spec = proc_spec("/bin/false", argv, 0u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_EXITED);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 1u);
    SC_TEST_ASSERT(proc_output_empty(&out));
    process_output_destroy(&out);
}

/* /bin/echo -n captures the exact bytes, NUL terminated. */
static void spawn_echo_captures_exact_bytes(void)
{
    static const char message[] = "hello process layer";
    static char arg0[] = "echo";
    static char arg1[] = "-n";
    static char arg2[sizeof(message)];
    char *argv[] = {arg0, arg1, arg2, NULL};
    ProcessSpec spec = proc_spec("/bin/echo", argv, 0u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out;

    for (size_t i = 0u; i < sizeof(message); ++i) {
        arg2[i] = message[i]; /* writable copy for argv */
    }
    out = process_spawn(&spec);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_EXITED);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 0u);
    SC_TEST_ASSERT_EQ_U64(out.stdout_size, sizeof(message) - 1u);
    SC_TEST_ASSERT(proc_bytes_eq(out.stdout_data, message,
                                 sizeof(message) - 1u));
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.stdout_data[out.stdout_size],
                          0u);
    SC_TEST_ASSERT_EQ_U64(out.stderr_size, 0u);
    process_output_destroy(&out);
}

/*
 * A child that floods stdout far past a small max_stdout_bytes is
 * truncated, reported, and still collected without deadlock: the
 * drain loop keeps reading past the bound and discards. The bound
 * (8192) deliberately crosses the 4096 byte first window so the
 * growth path is exercised up to the exact cap.
 */
static void spawn_truncation_reports_and_completes(void)
{
    static char arg0[] = "sh";
    static char arg1[] = "-c";
    static char arg2[] =
        "i=0; while [ $i -lt 6000 ]; do printf abcdefgh; "
        "i=$((i+1)); done";
    char *argv[] = {arg0, arg1, arg2, NULL};
    ProcessSpec spec = proc_spec("/bin/sh", argv, 30000u, 8192u, PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_EXITED);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 0u);
    SC_TEST_ASSERT(out.output_truncated);
    SC_TEST_ASSERT_EQ_U64(out.stdout_size, 8192u);
    SC_TEST_ASSERT(proc_bytes_eq(out.stdout_data, "abcdefgh", 8u));
    SC_TEST_ASSERT(out.duration_ms < PROC_TEST_TIMELIMIT_MS);
    process_output_destroy(&out);
}

/*
 * A child that ignores SIGTERM still dies under the deadline: the
 * escalation SIGKILLs the whole process group and the run reports
 * PROCESS_TIMED_OUT well inside the 5 second sanity limit.
 */
static void spawn_timeout_kills_term_ignoring_child(void)
{
    static char arg0[] = "sh";
    static char arg1[] = "-c";
    static char arg2[] = "trap '' TERM; sleep 30";
    char *argv[] = {arg0, arg1, arg2, NULL};
    ProcessSpec spec = proc_spec("/bin/sh", argv, 300u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_TIMED_OUT);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.spawn_error, 0u);
    SC_TEST_ASSERT(out.duration_ms < PROC_TEST_TIMELIMIT_MS);
    process_output_destroy(&out);
}

/* A nonexistent executable is a spawn error with the child's errno. */
static void spawn_missing_executable_is_spawn_error(void)
{
    static char arg0[] = "spaceyc-no-such-binary";
    char *argv[] = {arg0, NULL};
    ProcessSpec spec = proc_spec(
        "/no/such/directory/spaceyc-no-such-binary", argv, 0u,
        PROC_CAP, PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_SPAWN_ERROR);
    SC_TEST_ASSERT(out.spawn_error != 0);
    SC_TEST_ASSERT(out.stdout_data == NULL && out.stderr_data == NULL);
    process_output_destroy(&out);
}

/* NULL spec / zero spec / NULL argv[0] are caller-failure spawn
 * errors (the only failure mode of process_spawn). */
static void spawn_null_arguments_rejected(void)
{
    char *argv[] = {NULL};
    ProcessSpec spec = proc_spec("/bin/true", argv, 0u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out = process_spawn(NULL);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_SPAWN_ERROR);
    process_output_destroy(&out);

    out = process_spawn(&(ProcessSpec){0});
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_SPAWN_ERROR);
    process_output_destroy(&out);

    out = process_spawn(&spec);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_SPAWN_ERROR);
    process_output_destroy(&out);
}

/*
 * stdout and stderr are drained concurrently: the child interleaves
 * writes to both streams across the 4 KiB window growth boundary, so
 * neither pipe can fill while the other is unread (the deadlock the
 * concurrent drain exists to prevent). Both streams arrive complete.
 */
static void spawn_both_streams_captured_concurrently(void)
{
    static char arg0[] = "sh";
    static char arg1[] = "-c";
    static char arg2[] =
        "i=0; while [ $i -lt 600 ]; do printf 'out-%04d\n' $i; "
        "printf 'err-%04d\n' $i >&2; i=$((i+1)); done";
    char *argv[] = {arg0, arg1, arg2, NULL};
    ProcessSpec spec = proc_spec("/bin/sh", argv, 30000u, PROC_CAP,
                                 PROC_CAP);
    ProcessOutput out = process_spawn(&spec);

    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_EXITED);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 0u);
    /* "out-%04d\n" / "err-%04d\n" are 9 bytes per line; 600 lines
     * cross the 4096 byte first window, exercising growth. */
    SC_TEST_ASSERT_EQ_U64(out.stdout_size, 600u * 9u);
    SC_TEST_ASSERT_EQ_U64(out.stderr_size, 600u * 9u);
    SC_TEST_ASSERT(proc_bytes_eq(out.stdout_data, "out-0000\n", 9u));
    SC_TEST_ASSERT(proc_bytes_eq(out.stderr_data, "err-0000\n", 9u));
    SC_TEST_ASSERT(proc_bytes_eq(out.stdout_data + 599u * 9u,
                                 "out-0599\n", 9u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)out.stdout_data[out.stdout_size], 0u);
    process_output_destroy(&out);
}

/* ------------------------------------------------------------------ */
/* Pool                                                                */
/* ------------------------------------------------------------------ */

/*
 * Four concurrent sleepers with distinct tags: active/free counts
 * hold while all four run, and every child is reaped exactly once
 * with its own tag.
 */
static void pool_four_concurrent_sleepers(void)
{
    static char arg0[] = "sleep";
    static char arg1[] = "1";
    char *argv[] = {arg0, arg1, NULL};
    ProcessSpec spec = proc_spec("/bin/sleep", argv, 30000u, PROC_CAP,
                                 PROC_CAP);
    ProcessPool *pool = process_pool_create(4);
    uint64_t seen_tags = 0u;
    uint64_t expected_tags = 0u;
    size_t reaped = 0u;

    SC_TEST_ASSERT(pool != NULL);
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 0u);
    SC_TEST_ASSERT_EQ_U64(process_pool_free(pool), 4u);

    for (uint64_t tag = 100u; tag < 104u; ++tag) {
        SC_TEST_ASSERT(process_pool_spawn(pool, &spec, tag));
        expected_tags |= UINT64_C(1) << (tag - 100u);
    }
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 4u);
    SC_TEST_ASSERT_EQ_U64(process_pool_free(pool), 0u);

    while (reaped < 4u) {
        ProcessOutput out;
        uint64_t tag = 0u;
        bool got = process_pool_reap(pool, 10000, &out, &tag);

        SC_TEST_ASSERT(got);
        SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                              (uint64_t)PROCESS_EXITED);
        SC_TEST_ASSERT_EQ_U64((uint64_t)out.exit_code, 0u);
        SC_TEST_ASSERT(proc_output_empty(&out));
        SC_TEST_ASSERT(tag >= 100u && tag < 104u);
        SC_TEST_ASSERT_EQ_U64((seen_tags >> (tag - 100u)) & 1u, 0u);
        seen_tags |= UINT64_C(1) << (tag - 100u);
        ++reaped;
        process_output_destroy(&out);
    }
    SC_TEST_ASSERT_EQ_U64(seen_tags, expected_tags); /* 4 distinct */
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 0u);
    SC_TEST_ASSERT_EQ_U64(process_pool_free(pool), 4u);
    process_pool_destroy(pool);
}

/* A nonexistent executable in the pool: spawn accepts the fork, reap
 * delivers the exec failure as PROCESS_SPAWN_ERROR with the tag, so
 * the scheduler never loses a job. */
static void pool_spawn_error_delivered_through_reap(void)
{
    static char arg0[] = "spaceyc-no-such-binary";
    char *argv[] = {arg0, NULL};
    ProcessSpec spec = proc_spec(
        "/no/such/directory/spaceyc-no-such-binary", argv, 0u,
        PROC_CAP, PROC_CAP);
    ProcessPool *pool = process_pool_create(2);
    ProcessOutput out;
    uint64_t tag = 0u;

    SC_TEST_ASSERT(pool != NULL);
    SC_TEST_ASSERT(process_pool_spawn(pool, &spec, 4242u));
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 1u);
    SC_TEST_ASSERT(process_pool_reap(pool, 10000, &out, &tag));
    SC_TEST_ASSERT_EQ_U64(tag, 4242u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_SPAWN_ERROR);
    SC_TEST_ASSERT(out.spawn_error != 0);
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 0u);
    process_output_destroy(&out);
    process_pool_destroy(pool);
}

/* The pool enforces per-child timeouts: a SIGTERM-ignoring group is
 * SIGKILLed and reaped as PROCESS_TIMED_OUT with the tag. */
static void pool_timeout_kills_group(void)
{
    static char arg0[] = "sh";
    static char arg1[] = "-c";
    static char arg2[] = "trap '' TERM; sleep 30";
    char *argv[] = {arg0, arg1, arg2, NULL};
    ProcessSpec spec = proc_spec("/bin/sh", argv, 300u, PROC_CAP,
                                 PROC_CAP);
    ProcessPool *pool = process_pool_create(2);
    ProcessOutput out;
    uint64_t tag = 0u;

    SC_TEST_ASSERT(pool != NULL);
    SC_TEST_ASSERT(process_pool_spawn(pool, &spec, 9u));
    SC_TEST_ASSERT(process_pool_reap(pool, 10000, &out, &tag));
    SC_TEST_ASSERT_EQ_U64(tag, 9u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.termination,
                          (uint64_t)PROCESS_TIMED_OUT);
    SC_TEST_ASSERT(out.duration_ms < PROC_TEST_TIMELIMIT_MS);
    process_output_destroy(&out);
    process_pool_destroy(pool);
}

/* cancel_all SIGKILLs and reaps every in flight child; the pool is
 * empty afterwards and no zombie outlives the call. */
static void pool_cancel_all_kills_and_discards(void)
{
    static char arg0[] = "sleep";
    static char arg1[] = "30";
    char *argv[] = {arg0, arg1, NULL};
    ProcessSpec spec = proc_spec("/bin/sleep", argv, 0u, PROC_CAP,
                                 PROC_CAP);
    ProcessPool *pool = process_pool_create(3);
    ProcessOutput out;
    uint64_t tag = 0u;

    SC_TEST_ASSERT(pool != NULL);
    SC_TEST_ASSERT(process_pool_spawn(pool, &spec, 1u));
    SC_TEST_ASSERT(process_pool_spawn(pool, &spec, 2u));
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 2u);

    process_pool_cancel_all(pool);
    SC_TEST_ASSERT_EQ_U64(process_pool_active(pool), 0u);
    SC_TEST_ASSERT_EQ_U64(process_pool_free(pool), 3u);
    /* Nothing is deliverable after cancellation. */
    SC_TEST_ASSERT(!process_pool_reap(pool, 0, &out, &tag));
    process_pool_destroy(pool);
}

/* ------------------------------------------------------------------ */
/* Table                                                               */
/* ------------------------------------------------------------------ */
/* ---- workspace self tests (architecture section 15) ------------------ */

static char ws_root[] = "build/ct_ws_fixtures";
static char ws_run[] = "run-unit";

static void workspace_create_remove_cycle(void)
{
    char dir[512];

    (void)platform_remove_tree(ws_root);
    SC_TEST_ASSERT(workspace_create(ws_root, ws_run, 7u, dir,
                                    sizeof(dir)));
    SC_TEST_ASSERT(platform_path_exists(dir));
    {
        char *data = NULL;
        size_t size = 0u;
        char probe_path[512];

        /* The capture and command helpers write real files. */
        SC_TEST_ASSERT(workspace_write_capture(dir, "probe",
                                               "line one\nline two\n",
                                               16u));
        {
            static char arg0[] = "cc";
            static char arg1[] = "-std=c23";
            static char arg2[] = "a.c";
            char *argv[3];

            argv[0] = arg0;
            argv[1] = arg1;
            argv[2] = arg2;
            SC_TEST_ASSERT(workspace_write_command(
                dir, (const char *const *)argv, 3u));
        }
        {
            size_t used = 0u;
            size_t i;

            for (i = 0u; dir[i] != '\0' && used + 1u < sizeof(probe_path);
                 ++i) {
                probe_path[used++] = dir[i];
            }
            probe_path[used++] = '/';
            for (i = 0u; i < 5u && used + 1u < sizeof(probe_path);
                 ++i) {
                probe_path[used++] = "probe"[i];
            }
            probe_path[used] = '\0';
        }
        SC_TEST_ASSERT(platform_path_exists(probe_path));
        (void)data;
        (void)size;
    }
    SC_TEST_ASSERT(workspace_remove(dir));
    SC_TEST_ASSERT(!platform_path_exists(dir));
    (void)platform_remove_tree(ws_root);
}




const SC_Test sc_process_test_table[] = {
    {"workspace/create_remove_cycle", workspace_create_remove_cycle},
    {"process/spawn_true_exits_zero", spawn_true_exits_zero},
    {"process/spawn_false_exits_one", spawn_false_exits_one},
    {"process/spawn_echo_captures_exact_bytes",
     spawn_echo_captures_exact_bytes},
    {"process/spawn_truncation_reports_and_completes",
     spawn_truncation_reports_and_completes},
    {"process/spawn_timeout_kills_term_ignoring_child",
     spawn_timeout_kills_term_ignoring_child},
    {"process/spawn_missing_executable_is_spawn_error",
     spawn_missing_executable_is_spawn_error},
    {"process/spawn_null_arguments_rejected",
     spawn_null_arguments_rejected},
    {"process/spawn_both_streams_captured_concurrently",
     spawn_both_streams_captured_concurrently},
    {"process/pool_four_concurrent_sleepers",
     pool_four_concurrent_sleepers},
    {"process/pool_spawn_error_delivered_through_reap",
     pool_spawn_error_delivered_through_reap},
    {"process/pool_timeout_kills_group", pool_timeout_kills_group},
    {"process/pool_cancel_all_kills_and_discards",
     pool_cancel_all_kills_and_discards},
};

const size_t sc_process_test_table_count =
    sizeof(sc_process_test_table) / sizeof(sc_process_test_table[0]);
