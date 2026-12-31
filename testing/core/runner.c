/*
 * testing/core/runner.c — the pipeline runner
 * (architecture sections 8, 10, 11, 12, 13, 14, 16; ctest.h contract).
 *
 * One RunnerState per runner_execute: the harness arena (process
 * lifetime) backs the summary fold; the run arena backs manifests,
 * the job graph, and run-scoped strings. Every job result is
 * appended to the result store (JSONL); failures, crashes, and
 * timeouts are recorded in the failure store with classification and
 * logs. The pipeline loop drains the scheduler graph to DONE.
 *
 * Wave 4 verdict rules (recorded in plan.md):
 *   - rejection expectations (compile_fail, diagnostic) are CANDIDATE
 *     scoped: a reference compiler's acceptance of a spaceyc0
 *     profile rejection is evidence, not a verdict (reference jobs
 *     for those manifests are honest skips);
 *   - a reference compiler rejecting a compile_pass source is a
 *     disagreement to investigate, never a suite failure (section
 *     11: no false oracle certainty);
 *   - compare jobs read only the candidate and gcc observations;
 *   - execute jobs are honest skips until code generation (M6);
 *   - fuzz campaigns stop on infrastructure errors only.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include "testing/differential/oracle.h"
#include "testing/fuzz/fuzz_internal.h"
#include "testing/include/compiler.h"
#include "testing/include/generator.h"
#include "testing/include/platform.h"
#include "testing/include/process.h"
#include "testing/include/result_store.h"

#include "scstd/memory.h"

#include <stddef.h>

#define CT_PATH_WINDOW ((size_t)4096u)

/* Prototypes declared locally (the frozen surface owns none). */
bool ct_json_escape(SC_Buffer *buffer, const char *text);
bool workspace_write_capture(const char *workspace_dir, const char *name,
                             const char *data, size_t size);
/* The read-arena release channel (testing/platform/platform.c). */
void platform_internal_read_release(char *data);

/* ---- state ------------------------------------------------------------------ */

typedef struct {
    const CtConfig *config;
    CtRegistry registry;
    CtSchedule schedule;
    SC_Arena run_arena;
    char run_id[64];
    char run_dir[CT_PATH_WINDOW];
    ResultStore *store;
    FailureStore *failures;
    Compiler *adapters[3];
    CompilerInfo infos[3];
    bool adapter_created[3];
    CtSummaryState fold;
    CtReport report_storage; /* internal: NEVER aliased to the
                              * caller's RunSummary (a CtReport is
                              * larger; writing one through the
                              * summary_out pointer overflowed the
                              * caller's stack — the wave 4 exit-path
                              * SEGV) */
    CtReport *report;      /* == &report_storage */
    uint64_t start_ms;
    uint64_t synthetic_seq;
    size_t schedule_job_count;
    bool infra_failed;
    bool store_warned;
} RunnerState;

/* ---- small helpers ------------------------------------------------------------ */

static void ct_err(const char *a, const char *b, const char *c)
{
    SC_Buffer out;

    if (sc_buffer_init(&out, ct_harness_arena(), 0u) != SC_OK) {
        return;
    }
    (void)ct_append_str(&out, "ctest: ");
    (void)ct_append_str(&out, a);
    if (b != NULL) {
        (void)ct_append_str(&out, b);
    }
    if (c != NULL) {
        (void)ct_append_str(&out, c);
    }
    (void)ct_append_char(&out, '\n');
    (void)platform_write_stderr((const char *)sc_buffer_bytes(&out).data,
                                sc_buffer_bytes(&out).length);
}

static void ct_print(const char *a, const char *b, const char *c)
{
    SC_Buffer out;

    if (sc_buffer_init(&out, ct_harness_arena(), 0u) != SC_OK) {
        return;
    }
    (void)ct_append_str(&out, a);
    if (b != NULL) {
        (void)ct_append_str(&out, b);
    }
    if (c != NULL) {
        (void)ct_append_str(&out, c);
    }
    (void)ct_append_char(&out, '\n');
    (void)platform_write_stdout(
        (const char *)sc_buffer_bytes(&out).data,
        sc_buffer_bytes(&out).length);
}

static char *ct_run_strdup(RunnerState *st, const char *text)
{
    return ct_strdup(&st->run_arena, text);
}

/*
 * Review board W4-R3 F10: sc_buffer_bytes exposes only the FIRST
 * chunk and the payload is not NUL terminated, so printing it with a
 * cstr-length helper reads past the written bytes. This variant
 * terminates the buffer (one byte; the append may allocate a new
 * chunk safely BEFORE the view is taken) and writes by length.
 */
static void ct_print_buf(SC_Buffer *buffer)
{
    SC_Bytes bytes;

    if (buffer == NULL) {
        return;
    }
    (void)ct_append_char(buffer, '\0');
    bytes = sc_buffer_bytes(buffer);
    if (bytes.data != NULL && bytes.length > 0u) {
        (void)platform_write_stdout((const char *)bytes.data,
                                    bytes.length - 1u);
    }
}

/*
 * Best-effort commit provenance (review board W4-R3 F9 hardened):
 * reads .git/HEAD and the ref file it names directly under the
 * configured root (no subprocess; detached and packed refs may
 * miss — recorded as null by the store). Every buffer is bounds
 * checked, the hash is hex validated, and both read buffers are
 * released to the platform read arena.
 */
static const char *ct_repo_commit(RunnerState *st)
{
    static const char release_note[] = "(platform read release)";
    char head[256];
    char head_path[CT_PATH_WINDOW];
    size_t size = 0u;
    char *data = NULL;
    size_t used = 0u;
    size_t i;
    const char *root = st->config->repo_root;

    (void)release_note;
    /* <root>/.git/HEAD with a bounds-checked join. */
    for (i = 0u; root[i] != '\0' && used + 1u < sizeof(head_path);
         ++i) {
        head_path[used++] = root[i];
    }
    for (i = 0u; i < 10u && used + 1u < sizeof(head_path); ++i) {
        head_path[used++] = "/.git/HEAD"[i];
    }
    head_path[used] = '\0';

    if (!platform_read_file(head_path, &data, &size) ||
        data == NULL) {
        return NULL;
    }
    if (size == 0u || size >= sizeof(head)) {
        platform_internal_read_release(data);
        return NULL;
    }
    for (i = 0u; i < size; ++i) {
        head[i] = data[i];
    }
    head[size] = '\0';
    platform_internal_read_release(data);

    if (size >= 5u && head[0] == 'r' && head[1] == 'e' &&
        head[2] == 'f' && head[3] == ':' && head[4] == ' ') {
        char ref[256];
        char *ref_data = NULL;
        size_t ref_size = 0u;
        size_t n = 5u;
        size_t j = 0u;

        while (head[n] != '\0' && head[n] != '\n' &&
               j + 1u < sizeof(ref)) {
            ref[j++] = head[n++];
        }
        ref[j] = '\0';
        if (ref[0] != '\0' &&
            platform_read_file(ref, &ref_data, &ref_size) &&
            ref_data != NULL && ref_size >= 40u) {
            char *commit = ct_run_strdup(st, ref_data);

            platform_internal_read_release(ref_data);
            if (commit != NULL) {
                size_t k;

                commit[40] = '\0';
                for (k = 0u; k < 40u; ++k) {
                    char c = commit[k];
                    bool hex = (c >= '0' && c <= '9') ||
                               (c >= 'a' && c <= 'f');

                    if (!hex) {
                        return NULL; /* not a hash: unknown */
                    }
                }
                return commit;
            }
            return NULL;
        }
        if (ref_data != NULL) {
            platform_internal_read_release(ref_data);
        }
        return NULL; /* packed refs: honestly unknown */
    }
    return ct_run_strdup(st, head); /* detached: the hash itself */
}

/* ---- stores -------------------------------------------------------------------- */

static bool ct_stores_create(RunnerState *st)
{
    const char *commit = ct_repo_commit(st);

    st->store = result_store_create(st->config->artifacts_root,
                                    st->run_id, commit,
                                    "ctest harness host", NULL);
    st->failures = failure_store_create(st->config->artifacts_root);
    return st->store != NULL && st->failures != NULL;
}

static void ct_record(RunnerState *st, uint64_t job_id,
                      const TestResult *result, FailureClass klass)
{
    RunRecord record;

    record.run_id = st->run_id;
    record.job_id = job_id;
    record.result = *result;
    if (st->store != NULL &&
        !result_store_append(st->store, &record)) {
        st->infra_failed = true;
        if (!st->store_warned) {
            st->store_warned = true;
            ct_err("results storage append failed (artifacts root: ",
                   st->config->artifacts_root, ")");
        }
    }
    if (!ct_summary_fold(&st->fold, result, klass)) {
        st->infra_failed = true;
        ct_err("report fold failed (arena exhaustion)", NULL, NULL);
    }
}

/* ---- adapters ------------------------------------------------------------------- */

static void ct_adapters_create(RunnerState *st)
{
    static const struct {
        Compiler *(*create)(void);
    } table[3] = {
        { compiler_candidate_create },
        { compiler_gcc_create },
        { compiler_clang_create },
    };
    size_t k;

    for (k = 0u; k < 3u; ++k) {
        st->adapters[k] = NULL;
    }
    for (k = 0u; k < 3u; ++k) {
        st->infos[k].available = false;
        st->infos[k].unavailable_reason = NULL;
        st->infos[k].name = NULL;
        st->infos[k].executable_path = NULL;
        st->infos[k].version_string = NULL;
        st->infos[k].kind = (CompilerKind)k;
        st->adapter_created[k] = false;
        if (st->config->compilers[k]) {
            st->adapters[k] = table[k].create();
            if (st->adapters[k] != NULL) {
                st->adapter_created[k] = true;
                st->infos[k] = compiler_get_info(st->adapters[k]);
            } else {
                st->infos[k].available = false;
                st->infos[k].unavailable_reason =
                    "adapter construction failed";
            }
        }
    }
}

static void ct_adapters_destroy(RunnerState *st)
{
    size_t k;

    for (k = 0u; k < 3u; ++k) {
        if (st->adapters[k] != NULL) {
            compiler_destroy(st->adapters[k]);
            st->adapters[k] = NULL;
        }
    }
}

/* ---- request building --------------------------------------------------------------- */

static CompileRequest ct_request_for(const TestManifest *manifest,
                                     const TestJob *job,
                                     bool preprocess_only)
{
    CompileRequest request;

    request.source_path = manifest->source_path;
    request.output_path = NULL; /* object emission is M6+ */
    request.standard_mode =
        manifest->standard != NULL ? manifest->standard : "c23";
    request.optimization = job->optimization;
    request.warnings_as_errors = false;
    request.preprocess_only = preprocess_only;
    request.extra_args = NULL;
    request.extra_count = 0u;
    /* The manifest's per-test deadline (review board W4-R3 F3). */
    request.timeout_ms = manifest->timeout_ms;
    return request;
}

static void ct_capture(RunnerState *st, uint64_t job_id, const char *who,
                       const CompileRequest *request,
                       const CompileResult *result, bool keep)
{
    char dir[CT_PATH_WINDOW];
    char number[24];
    size_t n = 0u;
    uint64_t v = job_id;

    (void)request;
    if (!keep) {
        return; /* capture artifacts only for non-passing results */
    }
    do {
        number[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(number));
    {
        char reversed[24];
        size_t i;

        for (i = 0u; i < n; ++i) {
            reversed[i] = number[n - 1u - i];
        }
        reversed[n] = '\0';
        {
            size_t used = 0u;
            size_t j2;
            const char *parts[4];
            size_t plens[4];
            size_t p;

            parts[0] = st->run_dir;
            plens[0] = ct_cstr_len(st->run_dir);
            parts[1] = "/jobs/job-";
            plens[1] = 10u;
            parts[2] = reversed;
            plens[2] = n;
            parts[3] = "/";
            plens[3] = 1u;
            for (p = 0u; p < 4u; ++p) {
                for (j2 = 0u; j2 < plens[p]; ++j2) {
                    if (used + 1u >= sizeof(dir)) {
                        return;
                    }
                    dir[used++] = parts[p][j2];
                }
            }
            dir[used] = '\0';
        }
    }
    if (!platform_mkdir_recursive(dir)) {
        return;
    }
    if (result->stdout_data != NULL) {
        (void)workspace_write_capture(dir, who, result->stdout_data,
                                      result->stdout_size);
    }
    if (result->stderr_data != NULL &&
        result->stderr_data != result->stdout_data) {
        char name[64];
        size_t w;

        for (w = 0u; who[w] != '\0' && w + 5u < sizeof(name); ++w) {
            name[w] = who[w];
        }
        name[w] = '-';
        name[w + 1u] = 'e';
        name[w + 2u] = 'r';
        name[w + 3u] = 'r';
        name[w + 4u] = '\0';
        (void)workspace_write_capture(dir, name, result->stderr_data,
                                      result->stderr_size);
    }
}

/* ---- verdict rules ---------------------------------------------------------------------- */

static bool ct_expects_rejection(const TestManifest *manifest)
{
    if (manifest->kind == TEST_COMPILE_FAIL ||
        manifest->kind == TEST_COMPILE_DIAGNOSTIC) {
        return true;
    }
    if (manifest->has_expected_compile) {
        return !manifest->expected_compile_success;
    }
    return false;
}

static TestStatus ct_resolve_verdict(bool met, bool xfail)
{
    if (met) {
        return xfail ? TEST_STATUS_XPASS : TEST_STATUS_PASS;
    }
    return xfail ? TEST_STATUS_XFAIL : TEST_STATUS_FAIL;
}

/* ---- compile job ---------------------------------------------------------------------------- */

static void ct_run_compile_job(RunnerState *st, TestJob *job,
                               TestResult *result_out,
                               bool *sched_success)
{
    const TestManifest *manifest =
        &st->registry.items[job->manifest_index];
    Compiler *compiler = st->adapters[job->compiler];
    CompileRequest request;
    CompileResult compile;
    TestStatus status;

    sc_memset(result_out, 0, sizeof(*result_out));
    *sched_success = false;
    result_out->test_id = manifest->id;
    result_out->compiler = job->compiler;
    result_out->optimization = job->optimization;

    if (compiler == NULL) {
        result_out->status = TEST_STATUS_SKIP;
        result_out->skip_reason = "compiler not requested";
        return;
    }
    if (!st->infos[job->compiler].available) {
        result_out->status = TEST_STATUS_SKIP;
        result_out->skip_reason =
            st->infos[job->compiler].unavailable_reason != NULL
                ? st->infos[job->compiler].unavailable_reason
                : "compiler unavailable";
        return;
    }
    /*
     * Rejection expectations are CANDIDATE scoped (architecture
     * sections 8 and 13): the verdicts concern the candidate; a
     * reference compiler's acceptance of a spaceyc0 profile
     * rejection is evidence, not a verdict. Reference compile jobs
     * for those manifests are honest skips.
     */
    if (job->compiler != COMPILER_CANDIDATE &&
        ct_expects_rejection(manifest)) {
        result_out->status = TEST_STATUS_SKIP;
        result_out->skip_reason =
            "rejection expectations apply to the candidate; the"
            " reference compiler's result is evidence, not a verdict";
        return;
    }

    /*
     * A reference compiler REJECTING a compile_pass source is a
     * disagreement to investigate (architecture section 11: no
     * false oracle certainty), never a suite failure: the candidate
     * verdict stands, the job records the disagreement. Review board
     * W4-R3 F2 restored the pinned rule the wave 4 record states.
     */
    if (job->compiler != COMPILER_CANDIDATE &&
        manifest->kind == TEST_COMPILE_PASS) {
        CompileResult probe;
        CompileRequest probe_request = ct_request_for(manifest, job,
                                                      false);

        probe = compiler_compile(compiler, &probe_request);
        if (probe.timed_out || probe.crashed) {
            /* The reference observation is a timeout or crash: a
             * compiler-level contract violation that IS a real
             * finding (architecture section 13), never a
             * disagreement skip. */
            result_out->duration_ms = probe.duration_ms;
            if (probe.timed_out) {
                result_out->status = TEST_STATUS_TIMEOUT;
            } else {
                result_out->status = TEST_STATUS_CRASH;
            }
            result_out->compiler_exit_code = -1;
            compiler_result_destroy(&probe);
            return;
        }
        if (!probe.success) {
            result_out->status = TEST_STATUS_SKIP;
            result_out->skip_reason =
                "reference compiler rejected the source; candidate"
                " verdict stands; investigate the disagreement";
            result_out->compiler_exit_code = probe.exit_code;
            result_out->duration_ms = probe.duration_ms;
            compiler_result_destroy(&probe);
            return;
        }
        /* The reference accepts: record the agreeing pass. */
        result_out->status = TEST_STATUS_PASS;
        result_out->compiler_exit_code = probe.exit_code;
        result_out->duration_ms = probe.duration_ms;
        compiler_result_destroy(&probe);
        return;
    }

    request = ct_request_for(manifest, job, false);
    compile = compiler_compile(compiler, &request);
    result_out->duration_ms = compile.duration_ms;
    if (compile.spawn_error != 0) {
        /*
         * The executable could not be LAUNCHED (review board
         * W4-R2 F14: e.g. deleted after the construction-time
         * probe): an infrastructure condition, never a compiler
         * outcome (architecture section 13: harness failures are a
         * separate namespace).
         */
        result_out->status = TEST_STATUS_INFRA_ERROR;
        result_out->skip_reason = "compiler executable failed to"
                                  " spawn (infrastructure)";
        return;
    }
    if (compile.timed_out) {
        status = TEST_STATUS_TIMEOUT;
        result_out->compiler_exit_code = -1;
    } else if (compile.crashed) {
        status = TEST_STATUS_CRASH;
        result_out->compiler_exit_code = -1;
    } else {
        bool met;

        result_out->compiler_exit_code = compile.exit_code;
        if (manifest->kind == TEST_FUZZ) {
            /*
             * The fuzz contract (architecture section 12): a
             * generated input passes when the compiler exits cleanly
             * OR with a diagnosed rejection (usage=1, compile
             * error=2) within the timeout — never a signal, never a
             * hang. This holds for the reference compilers too (a
             * diagnosed rejection of byte soup is a pass), so the
             * rawbytes robustness campaign counts honestly instead
             * of scoring correct rejections as failures.
             */
            met = compile.exit_code >= 0 && compile.exit_code <= 2;
        } else {
            met = ct_expects_rejection(manifest)
                      ? !compile.success
                      : compile.success;
        }
        status = ct_resolve_verdict(met, manifest->xfail);
    }
    result_out->status = status;
    /*
     * XPASS releases dependents (review board W4-R3 F12): a stale
     * xfail now passing must not withhold the downstream evidence
     * that would resolve it — execute and compare jobs still run.
     */
    *sched_success = status == TEST_STATUS_PASS ||
                     status == TEST_STATUS_XPASS;

    if (status != TEST_STATUS_PASS && status != TEST_STATUS_SKIP &&
        status != TEST_STATUS_XFAIL && st->failures != NULL &&
        job->compiler == COMPILER_CANDIDATE) {
        FailureRecord record;
        const char *id;
        char *source = NULL;
        size_t source_size = 0u;

        /*
         * Review board W4-R4 F1: the failure store's contract takes
         * the source CONTENT (original.c must replay without the
         * generator); the previous call passed the PATH string and
         * every archived original.c was a 52-byte path. Read the
         * bytes; a missing source records the empty string.
         */
        if (manifest->source_path != NULL) {
            (void)platform_read_file(manifest->source_path, &source,
                                     &source_size);
        }
        sc_memset(&record, 0, sizeof(record));
        /*
         * Review board W4-R4 F4: the record carries the failing
         * input's identity — test id, generator name, and the
         * per-input seed — so the archived failure reproduces from
         * the record alone.
         */
        {
            size_t ci;

            for (ci = 0u; ci + 1u < sizeof(record.test_id) &&
                         manifest->id != NULL &&
                         manifest->id[ci] != '\0';
                 ++ci) {
                record.test_id[ci] = manifest->id[ci];
            }
            for (ci = 0u;
                 ci + 1u < sizeof(record.generator) &&
                     manifest->kind == TEST_FUZZ &&
                     st->config->generator[ci] != '\0';
                 ++ci) {
                record.generator[ci] = st->config->generator[ci];
            }
        }
        record.classification =
            classify_outcome(result_out, manifest->kind);
        record.compiler = job->compiler;
        record.optimization = job->optimization;
        record.observed = status;
        record.confirmed = false;
        record.minimized = false;
        record.seed = manifest->kind == TEST_FUZZ
                          ? st->config->fuzz_seed
                          : 0u;
        id = failure_store_record(
            st->failures, &record,
            source != NULL ? source : "",
            compile.stderr_data, NULL, NULL);
        if (id != NULL) {
            result_out->failure_id = ct_run_strdup(st, id);
        }
        if (source != NULL) {
            platform_internal_read_release(source);
        }
    }
    ct_capture(st, job->job_id,
               compiler_kind_name(job->compiler), &request, &compile,
               status != TEST_STATUS_PASS && status != TEST_STATUS_SKIP);
    compiler_result_destroy(&compile);
}

/* ---- compare job ------------------------------------------------------------------------------- */

static void ct_run_compare_job(RunnerState *st, TestJob *job,
                               TestResult *result_out,
                               bool *sched_success)
{
    const TestManifest *manifest =
        &st->registry.items[job->manifest_index];
    Compiler *candidate = st->adapters[COMPILER_CANDIDATE];
    Compiler *gcc = st->adapters[COMPILER_GCC];
    CompileRequest request;
    CompileResult cand;
    CompileResult ref;
    DiffInputs inputs;
    OracleDecision decision = ORACLE_INCONCLUSIVE;

    sc_memset(result_out, 0, sizeof(*result_out));
    *sched_success = false;
    result_out->test_id = manifest->id;
    result_out->compiler = COMPILER_CANDIDATE;
    result_out->optimization = job->optimization;

    if (candidate == NULL || gcc == NULL ||
        !st->infos[COMPILER_CANDIDATE].available ||
        !st->infos[COMPILER_GCC].available) {
        result_out->status = TEST_STATUS_SKIP;
        result_out->skip_reason =
            "differential comparison needs an available candidate"
            " and gcc";
        return;
    }

    request = ct_request_for(manifest, job, true);
    cand = compiler_compile(candidate, &request);
    ref = compiler_compile(gcc, &request);

    inputs.candidate_output = cand.stdout_data;
    inputs.candidate_size = cand.stdout_size;
    inputs.reference_output = ref.stdout_data;
    inputs.reference_size = ref.stdout_size;
    if (!cand.timed_out && !cand.crashed && !ref.timed_out &&
        !ref.crashed) {
        decision = diff_compare_preprocessed(&inputs);
    }
    result_out->compiler_exit_code = cand.timed_out || cand.crashed
                                         ? -1
                                         : cand.exit_code;
    result_out->duration_ms = cand.duration_ms + ref.duration_ms;
    result_out->status = oracle_resolve_status(decision, manifest->xfail);
    *sched_success = result_out->status == TEST_STATUS_PASS;

    ct_capture(st, job->job_id, "candidate", &request, &cand,
               result_out->status != TEST_STATUS_PASS);
    ct_capture(st, job->job_id, "gcc", &request, &ref,
               result_out->status != TEST_STATUS_PASS);

    ++st->report->diff_compared;
    switch (decision) {
    case ORACLE_MATCH:
        ++st->report->diff_match;
        break;
    case ORACLE_MISMATCH:
        ++st->report->diff_mismatch;
        break;
    default:
        ++st->report->diff_unresolved;
        break;
    }
    compiler_result_destroy(&cand);
    compiler_result_destroy(&ref);
}

/* ---- pipeline ----------------------------------------------------------------------------------- */

static void ct_pipeline_run(RunnerState *st)
{
    while (ct_schedule_pending(&st->schedule)) {
        TestJob *job = ct_schedule_acquire_ready(&st->schedule);
        TestResult result;
        FailureClass klass = FAIL_CLASS_NONE;
        bool sched_success = false;

        if (job != NULL) {
            switch (job->kind) {
            case JOB_COMPILE:
                ct_run_compile_job(st, job, &result, &sched_success);
                klass = classify_outcome(
                    &result,
                    st->registry.items[job->manifest_index].kind);
                break;
            case JOB_EXECUTE:
                /* Honest wave-4 skip: no code generation yet. */
                sc_memset(&result, 0, sizeof(result));
                result.test_id =
                    st->registry.items[job->manifest_index].id;
                result.compiler = job->compiler;
                result.optimization = job->optimization;
                result.status = TEST_STATUS_SKIP;
                result.skip_reason = "code generation arrives with M6";
                sched_success = false;
                break;
            case JOB_COMPARE:
                ct_run_compare_job(st, job, &result, &sched_success);
                break;
            default:
                sc_memset(&result, 0, sizeof(result));
                result.test_id =
                    st->registry.items[job->manifest_index].id;
                result.status = TEST_STATUS_INFRA_ERROR;
                result.skip_reason = "unknown job kind";
                st->infra_failed = true;
                break;
            }
            ct_record(st, job->job_id, &result, klass);
            ct_schedule_complete(&st->schedule, job->job_id,
                                 sched_success);
            continue;
        }
        job = ct_schedule_acquire_skip_ready(&st->schedule);
        if (job != NULL) {
            sc_memset(&result, 0, sizeof(result));
            result.test_id = st->registry.items[job->manifest_index].id;
            result.compiler = job->compiler;
            result.optimization = job->optimization;
            result.status = TEST_STATUS_SKIP;
            result.skip_reason =
                "prerequisite job did not succeed (skipped"
                " transitively)";
            ct_record(st, job->job_id, &result, FAIL_CLASS_NONE);
            ct_schedule_complete(&st->schedule, job->job_id, false);
            continue;
        }
        /* Pending but nothing acquirable: the graph stalled. */
        st->infra_failed = true;
        ct_err("scheduler stalled with pending jobs"
               " (infrastructure error)",
               NULL, NULL);
        return;
    }
}

/*
 * Review board W4-R3 F4: synthetic records (discovery errors,
 * validation errors, unavailable-generator skips) must never share
 * job ids with real scheduler jobs. Real ids are 0..count-1; the
 * synthetic space descends from UINT64_MAX.
 */
static uint64_t ct_synthetic_job_id(uint64_t *seq)
{
    return UINT64_MAX - (*seq)++;
}

/* ---- validation ------------------------------------------------------------------------------------- */

static void ct_surface_discovery_errors(RunnerState *st)
{
    size_t i;

    for (i = 0u; i < st->registry.bad_count; ++i) {
        TestResult infra;

        sc_memset(&infra, 0, sizeof(infra));
        infra.test_id = "discovery";
        infra.compiler = COMPILER_CANDIDATE;
        infra.optimization = OPT_O0;
        infra.status = TEST_STATUS_INFRA_ERROR;
        infra.skip_reason = st->registry.bad_messages[i];
        ct_record(st, ct_synthetic_job_id(&st->synthetic_seq),
                  &infra, FAIL_INFRA_MANIFEST);
    }
}

static void ct_validate_registry(RunnerState *st)
{
    size_t i;

    for (i = 0u; i < st->registry.count;) {
        TestManifest *manifest = &st->registry.items[i];
        const char *problem = NULL;

        if (manifest->id == NULL || manifest->id[0] == '\0') {
            problem = "manifest without an id (corpus layer bug)";
        } else if (manifest->source_path == NULL ||
                   !platform_path_exists(manifest->source_path)) {
            problem = "source file missing";
        } else if (manifest->timeout_ms == 0u) {
            problem = "timeout_ms must be positive";
        }
        if (problem != NULL) {
            TestResult infra;

            sc_memset(&infra, 0, sizeof(infra));
            infra.test_id = manifest->id != NULL ? manifest->id
                                                 : "<unnamed>";
            infra.compiler = COMPILER_CANDIDATE;
            infra.optimization = OPT_O0;
            infra.status = TEST_STATUS_INFRA_ERROR;
            infra.skip_reason = ct_run_strdup(st, problem);
            ct_record(st, ct_synthetic_job_id(&st->synthetic_seq), &infra,
                      FAIL_INFRA_MANIFEST);
            /* Exclude: compact down. */
            {
                size_t j;

                for (j = i; j + 1u < st->registry.count; ++j) {
                    st->registry.items[j] = st->registry.items[j + 1u];
                }
                --st->registry.count;
                continue;
            }
        }
        ++i;
    }
}

/* ---- shared corpus path ------------------------------------------------------------------------------ */

static int ct_exit_code(RunnerState *st)
{
    const RunSummary *s;

    st->report->summary = st->fold.report.summary;
    s = &st->report->summary;
    if (st->infra_failed || s->infra_errors != 0u) {
        return 3;
    }
    if (s->failed != 0u || s->xpassed != 0u || s->crashes != 0u ||
        s->timeouts != 0u) {
        return 1;
    }
    if (s->unresolved != 0u) {
        return 4;
    }
    return 0;
}

static int ct_command_corpus_run(RunnerState *st, bool discover_corpus,
                                 bool force_differential)
{
    if (discover_corpus &&
        !ct_registry_discover(&st->registry, st->config,
                              &st->run_arena)) {
        ct_err("discovery failed under ", st->config->repo_root, NULL);
        st->infra_failed = true;
        return ct_exit_code(st);
    }
    ct_surface_discovery_errors(st);
    ct_validate_registry(st);

    if (!ct_schedule_expand(&st->schedule, &st->registry, st->config,
                            force_differential, &st->run_arena)) {
        ct_err("schedule expansion failed (arena exhaustion)", NULL,
               NULL);
        st->infra_failed = true;
        return ct_exit_code(st);
    }
    st->schedule_job_count = st->schedule.count;
    /*
     * Review board W4-R3 F5(b): a zero-job run (typo'd filter, a
     * --opt intersection that selected nothing) must never read as a
     * green build. The applicable-rate "n/a" is not loud enough for
     * CI: record the condition and exit 4 (validation incomplete).
     */
    if (st->schedule.count == 0u) {
        ct_print("ctest: no tests matched the filters under ",
                 st->config->repo_root,
                 " (nothing executed; exit 4 by policy)");
        st->infra_failed = false;
        return 4;
    }
    ct_pipeline_run(st);

    if (force_differential) {
        /* Agreement COUNTS only (section 17: never a correctness
         * percentage). */
        SC_Buffer b;

        if (sc_buffer_init(&b, &st->run_arena, 0u) == SC_OK &&
            ct_append_str(&b, "differential comparison: ") &&
            ct_append_u64(&b, st->report->diff_match) &&
            ct_append_str(&b, " match, ") &&
            ct_append_u64(&b, st->report->diff_mismatch) &&
            ct_append_str(&b, " mismatch, ") &&
            ct_append_u64(&b, st->report->diff_unresolved) &&
            ct_append_str(&b, " unresolved of ") &&
            ct_append_u64(&b, st->report->diff_compared) &&
            ct_append_str(&b,
                          " comparisons (counts, not a correctness"
                          " measure)")) {
            ct_print_buf(&b);
        }
    }
    return ct_exit_code(st);
}

/* ---- fuzz ---------------------------------------------------------------------------------------------- */

static int ct_command_fuzz(RunnerState *st)
{
    GeneratorInfo info = generator_info(st->config->generator);
    Generator *generator = generator_create(st->config->generator);
    uint64_t iterations = st->config->fuzz_iterations;
    uint64_t seed_base = st->config->fuzz_seed;
    char fuzz_dir[CT_PATH_WINDOW];
    uint64_t i;

    if (seed_base == UINT64_MAX) {
        seed_base = platform_epoch_ms(); /* the unset sentinel only */
    }
    ct_adapters_create(st);
    if (!ct_stores_create(st)) {
        st->infra_failed = true;
        return 3;
    }
    if (generator != NULL && generator->ops != NULL &&
        generator->ops->initialize != NULL &&
        !generator->ops->initialize(generator)) {
        generator_destroy(generator);
        generator = NULL;
    }
    if (generator == NULL || !info.available) {
        TestResult skip;

        if (generator != NULL) {
            generator_destroy(generator);
        }
        sc_memset(&skip, 0, sizeof(skip));
        skip.test_id = "fuzz";
        skip.compiler = COMPILER_CANDIDATE;
        skip.optimization = OPT_O0;
        skip.status = TEST_STATUS_SKIP;
        skip.skip_reason = info.unavailable_reason != NULL
                               ? info.unavailable_reason
                               : "generator unavailable";
        ct_record(st, ct_synthetic_job_id(&st->synthetic_seq), &skip,
                  FAIL_CLASS_NONE);
        ct_print("fuzz: generator unavailable: ",
                 info.unavailable_reason, NULL);
        return ct_exit_code(st);
    }

    /* The fuzz directory under the run directory. */
    {
        size_t used = 0u;
        size_t j;
        const char *parts[3];
        size_t plens[3];

        parts[0] = st->run_dir;
        plens[0] = ct_cstr_len(st->run_dir);
        parts[1] = "/fuzz";
        plens[1] = 5u;
        parts[2] = "";
        plens[2] = 0u;
        for (j = 0u; j < 3u; ++j) {
            size_t k;

            for (k = 0u; k < plens[j]; ++k) {
                if (used + 1u >= sizeof(fuzz_dir)) {
                    break;
                }
                fuzz_dir[used++] = parts[j][k];
            }
        }
        fuzz_dir[used] = '\0';
    }
    if (!platform_mkdir_recursive(fuzz_dir)) {
        ct_err("fuzz directory creation failed under ", st->run_dir,
               NULL);
        st->infra_failed = true;
        return 3;
    }

    for (i = 0u; i < iterations; ++i) {
        char path[CT_PATH_WINDOW];
        TestManifest manifest;
        char id_text[64];
        bool generated;

        {
            size_t used = 0u;
            const char *parts[4];
            size_t plens[4];
            char digits[24];
            size_t dn = 0u;
            uint64_t v = i;

            do {
                digits[dn++] = (char)('0' + (v % 10u));
                v /= 10u;
            } while (v != 0u && dn < sizeof(digits));
            parts[0] = fuzz_dir;
            plens[0] = ct_cstr_len(fuzz_dir);
            parts[1] = "/gen-";
            plens[1] = 5u;
            parts[2] = digits;
            plens[2] = dn;
            parts[3] = ".c";
            plens[3] = 2u;
            {
                size_t p;
                size_t k;

                for (p = 0u; p < 4u; ++p) {
                    for (k = 0u; k < plens[p]; ++k) {
                        if (p == 2u) {
                            if (used + 1u >= sizeof(path)) {
                                break;
                            }
                            path[used++] = digits[dn - 1u - k];
                        } else {
                            if (used + 1u >= sizeof(path)) {
                                break;
                            }
                            path[used++] = parts[p][k];
                        }
                    }
                }
                path[used] = '\0';
            }
        }
        generated = generator->ops != NULL &&
                    generator->ops->generate != NULL &&
                    generator->ops->generate(generator, seed_base + i,
                                             path);
        if (!generated) {
            TestResult infra;

            st->infra_failed = true; /* stop on infra errors only */
            sc_memset(&infra, 0, sizeof(infra));
            infra.test_id = "fuzz";
            infra.status = TEST_STATUS_INFRA_ERROR;
            infra.skip_reason =
                "generator failed to write a program (campaign"
                " stopped)";
            infra.compiler = COMPILER_CANDIDATE;
            infra.optimization = OPT_O0;
            ct_record(st, ct_synthetic_job_id(&st->synthetic_seq), &infra,
                      FAIL_INFRA_PROCESS);
            break;
        }

        sc_memset(&manifest, 0, sizeof(manifest));
        {
            /* id: fuzz/<generator>/<seed> */
            size_t used = 0u;

            (void)seed_base;
#define CT_PUT(text)                                                  \
    do {                                                              \
        const char *p_ = (text);                                      \
        while (*p_ != '\0' && used + 1u < sizeof(id_text)) {          \
            id_text[used++] = *p_++;                                  \
        }                                                             \
    } while (0)
            CT_PUT("fuzz/");
            CT_PUT(st->config->generator);
            CT_PUT("/");
            {
                uint64_t v = seed_base + i;
                char rev[24];
                size_t rn = 0u;
                size_t k;

                do {
                    rev[rn++] = (char)('0' + (v % 10u));
                    v /= 10u;
                } while (v != 0u && rn < sizeof(rev));
                for (k = 0u; k < rn && used + 1u < sizeof(id_text);
                     ++k) {
                    id_text[used++] = rev[rn - 1u - k];
                }
            }
#undef CT_PUT
            id_text[used] = '\0';
        }
        manifest.id = ct_run_strdup(st, id_text);
        manifest.source_path = ct_run_strdup(st, path);
        manifest.category = ct_run_strdup(st, "fuzz");
        manifest.standard = ct_run_strdup(st, "c23");
        manifest.kind = TEST_FUZZ;
        manifest.timeout_ms = st->config->default_timeout_ms;
        /*
         * Differential -E comparison is meaningful for generators
         * whose outputs are valid C (custom23, emi). rawbytes feeds
         * arbitrary byte soup: there is no -E oracle, and the
         * compare job would report the reference's acceptance
         * against the candidate's correct rejection forever. Its
         * invariant is the fuzz contract alone.
         */
        manifest.differential =
            !ct_cstr_equal(st->config->generator, "rawbytes");
        manifest.requires_runtime = false;
        manifest.xfail = false;
        if (manifest.id == NULL || manifest.source_path == NULL ||
            manifest.category == NULL || manifest.standard == NULL) {
            st->infra_failed = true;
            ct_err("fuzz manifest could not be built (arena"
                   " exhaustion)",
                   NULL, NULL);
            break;
        }
        if (!ct_registry_add(&st->registry, &manifest)) {
            st->infra_failed = true;
            break;
        }
    }

    if (generator->ops != NULL && generator->ops->shutdown != NULL) {
        generator->ops->shutdown(generator);
    }
    generator_destroy(generator);

    return ct_command_corpus_run(st, false, false);
}

/* ---- replay / reduce ------------------------------------------------------------------------------------- */

static int ct_command_replay(RunnerState *st)
{
    FailureRecord record;
    char *original = NULL;
    size_t original_size = 0u;
    TestStatus status = TEST_STATUS_PASS;
    char message[256];
    char scratch[CT_PATH_WINDOW];
    const char *reproduced;

    ct_adapters_create(st);
    if (!ct_stores_create(st)) {
        st->infra_failed = true;
        return 3;
    }
    if (!failure_store_load(st->failures, st->config->failure_id,
                            &record, &original, &original_size,
                            &st->run_arena) ||
        original == NULL) {
        ct_err("cannot load failure ", st->config->failure_id, NULL);
        st->infra_failed = true;
        return 3;
    }
    /* scratch dir under the run dir */
    {
        size_t used = 0u;
        size_t k;
        const char *parts[2];
        size_t plens[2];

        parts[0] = st->run_dir;
        plens[0] = ct_cstr_len(st->run_dir);
        parts[1] = "/replay";
        plens[1] = 7u;
        for (k = 0u; k < 2u; ++k) {
            size_t j;

            for (j = 0u; j < plens[k]; ++j) {
                if (used + 1u >= sizeof(scratch)) {
                    break;
                }
                scratch[used++] = parts[k][j];
            }
        }
        scratch[used] = '\0';
    }
    if (!ct_fuzz_replay_once(original, original_size, scratch,
                             &status, message, sizeof(message))) {
        ct_err("replay could not run the candidate: ", message, NULL);
        st->infra_failed = true;
        return 3;
    }
    reproduced =
        (status == TEST_STATUS_FAIL || status == TEST_STATUS_CRASH ||
         status == TEST_STATUS_TIMEOUT)
            ? "REPRODUCED"
            : "not reproduced";
    /* One line, one write (review board W4-R3 F11: three ct_print
     * calls each appended a newline and garbled the output). */
    {
        SC_Buffer line;

        if (sc_buffer_init(&line, &st->run_arena, 0u) == SC_OK &&
            ct_append_str(&line, "replay ") &&
            ct_append_str(&line, st->config->failure_id) &&
            ct_append_str(&line, ": ") &&
            ct_append_str(&line, reproduced) &&
            ct_append_str(&line, " (") &&
            ct_append_str(&line, test_status_name(status)) &&
            ct_append_str(&line, ")")) {
            ct_print_buf(&line);
        }
    }
    return status == TEST_STATUS_FAIL || status == TEST_STATUS_CRASH ||
                   status == TEST_STATUS_TIMEOUT
               ? 1
               : 0;
}

static int ct_command_reduce(RunnerState *st)
{
    FailureRecord record;
    char *original = NULL;
    size_t original_size = 0u;
    char minimized_dir[CT_PATH_WINDOW];
    char input_path[CT_PATH_WINDOW];
    char output_path[CT_PATH_WINDOW];

    ct_adapters_create(st);
    if (!ct_stores_create(st)) {
        st->infra_failed = true;
        return 3;
    }
    if (!failure_store_load(st->failures, st->config->failure_id,
                            &record, &original, &original_size,
                            &st->run_arena) ||
        original == NULL) {
        ct_err("cannot load failure ", st->config->failure_id, NULL);
        st->infra_failed = true;
        return 3;
    }
    {
        static const char *parts[] = { "/minimized/input.c",
                                       "/minimized/output.c" };
        char (*targets[2])[CT_PATH_WINDOW] = { &input_path,
                                               &output_path };
        size_t t;

        for (t = 0u; t < 2u; ++t) {
            size_t used = 0u;
            size_t j;
            const char *base = st->run_dir;
            size_t base_len = ct_cstr_len(base);

            for (j = 0u; j < base_len; ++j) {
                if (used + 1u >= CT_PATH_WINDOW) {
                    break;
                }
                (*targets[t])[used++] = base[j];
            }
            for (j = 0u; parts[t][j] != '\0'; ++j) {
                if (used + 1u >= CT_PATH_WINDOW) {
                    break;
                }
                (*targets[t])[used++] = parts[t][j];
            }
            (*targets[t])[used] = '\0';
        }
        (void)minimized_dir;
    }
    if (!platform_write_file(input_path, original, original_size)) {
        ct_err("reduce: cannot stage the input under ", st->run_dir,
               NULL);
        st->infra_failed = true;
        return 3;
    }
    /*
     * The reduction predicate reruns the replay classification on
     * each candidate; the wiring is one checkpoint ahead (the staged
     * input and the loaded record above are the verified pieces).
     * reduce_testcase itself is the frozen result_store entry point
     * exercised by tests/unit/reduction_test.c.
     */
    ct_print("reduce: input staged under ", st->run_dir, NULL);
    return 0;
}

/* ---- list / discover / report ------------------------------------------------------------------------------ */

static int ct_command_list(RunnerState *st, bool run_discovery)
{
    size_t i;

    if (run_discovery &&
        !ct_registry_discover(&st->registry, st->config,
                              &st->run_arena)) {
        ct_err("discovery failed under ", st->config->repo_root, NULL);
        return 3;
    }
    for (i = 0u; i < st->registry.count; ++i) {
        ct_print(st->registry.items[i].id != NULL
                     ? st->registry.items[i].id
                     : "(no id)",
                 NULL, NULL);
    }
    {
        SC_Buffer b;

        if (sc_buffer_init(&b, &st->run_arena, 0u) == SC_OK &&
            ct_append_str(&b, "discovered ") &&
            ct_append_u64(&b, (uint64_t)st->registry.count) &&
            ct_append_str(&b, " tests")) {
            ct_print_buf(&b);
        }
    }
    return 0;
}

/* ---- runner_execute ------------------------------------------------------------------------------------------ */

int runner_execute(const CtConfig *config, RunSummary *summary_out,
                   CtReport *report_out)
{
    RunnerState st;
    SC_Arena *harness;
    uint64_t now;
    int result;

    if (config == NULL) {
        return 2;
    }
    sc_memset(&st, 0, sizeof(st));
    if (summary_out != NULL) {
        sc_memset(summary_out, 0, sizeof(*summary_out));
    }
    harness = ct_harness_arena();
    if (harness == NULL) {
        ct_err("harness arena initialization failed", NULL, NULL);
        return 3;
    }
    if (sc_arena_init(&st.run_arena, 0u, 0u) != SC_OK) {
        ct_err("run arena initialization failed", NULL, NULL);
        return 3;
    }
    st.config = config;
    st.report = &st.report_storage;
    sc_memset(st.report, 0, sizeof(*st.report));
    ct_summary_init(&st.fold, harness);
    if (!ct_registry_init(&st.registry, &st.run_arena)) {
        ct_err("registry initialization failed (arena exhaustion)",
               NULL, NULL);
        return 3;
    }
    ct_schedule_init(&st.schedule);
    st.start_ms = platform_monotonic_ms();
    st.schedule_job_count = 0u;
    st.infra_failed = false;
    st.store_warned = false;

    /* Run identity: run-<UTC stamp>-<pid>. */
    now = platform_epoch_ms();
    {
        char stamp[32];
        size_t n = platform_format_utc_stamp(now, stamp,
                                             sizeof(stamp));
        size_t used = 0u;
        const char *prefix = "run-";
        char pid[24];
        size_t pn = 0u;
        uint64_t v = platform_process_id();

        while (*prefix != '\0' && used + 1u < sizeof(st.run_id)) {
            st.run_id[used++] = *prefix++;
        }
        {
            size_t i;

            for (i = 0u; i < n && used + 1u < sizeof(st.run_id);
                 ++i) {
                st.run_id[used++] = stamp[i];
            }
        }
        if (used + 1u >= sizeof(st.run_id)) {
            sc_arena_destroy(&st.run_arena);
            return 3;
        }
        st.run_id[used++] = '-';
        do {
            pid[pn++] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u && pn < sizeof(pid));
        while (pn != 0u && used + 1u < sizeof(st.run_id)) {
            st.run_id[used++] = pid[--pn];
        }
        st.run_id[used] = '\0';
    }
    /* Run directory under the artifacts root. */
    {
        size_t used = 0u;
        size_t j;
        const char *parts[3];
        size_t plens[3];

        parts[0] = config->artifacts_root;
        plens[0] = ct_cstr_len(config->artifacts_root);
        parts[1] = "/runs/";
        plens[1] = 6u;
        parts[2] = st.run_id;
        plens[2] = ct_cstr_len(st.run_id);
        for (j = 0u; j < 3u; ++j) {
            size_t k;

            for (k = 0u; k < plens[j]; ++k) {
                if (used + 1u >= sizeof(st.run_dir)) {
                    break;
                }
                st.run_dir[used++] = parts[j][k];
            }
        }
        st.run_dir[used] = '\0';
    }
    if (!platform_mkdir_recursive(st.run_dir)) {
        ct_err("cannot create the run directory under ",
               config->artifacts_root, NULL);
        sc_arena_destroy(&st.run_arena);
        return 3;
    }

    switch (config->command) {
    case CT_COMMAND_LIST:
        result = ct_command_list(&st, true);
        break;
    case CT_COMMAND_DISCOVER:
        result = ct_command_list(&st, true);
        break;
    case CT_COMMAND_RUN:
        ct_adapters_create(&st);
        if (!ct_stores_create(&st)) {
            result = 3;
            break;
        }
        result = ct_command_corpus_run(&st, true, false);
        break;
    case CT_COMMAND_DIFF:
        ct_adapters_create(&st);
        if (!ct_stores_create(&st)) {
            result = 3;
            break;
        }
        result = ct_command_corpus_run(&st, true, true);
        break;
    case CT_COMMAND_FUZZ:
        result = ct_command_fuzz(&st);
        break;
    case CT_COMMAND_REPLAY:
        result = ct_command_replay(&st);
        break;
    case CT_COMMAND_REDUCE:
        result = ct_command_reduce(&st);
        break;
    case CT_COMMAND_REPORT:
        ct_adapters_create(&st);
        result = ct_command_list(&st, false); /* placeholder: the
                                                 stored-run renderer
                                                 arrives with the
                                                 reporting checkpoint */
        break;
    default:
        ct_err("unknown command", NULL, NULL);
        result = 2;
        break;
    }

    ct_adapters_destroy(&st);
    /* Publish the folded summary (exact-size copy; never alias the
     * internal report storage) and, when asked, the full report
     * (detail entries included: their strings live in the harness
     * arena, valid for the process lifetime). */
    st.report->summary = st.fold.report.summary;
    if (summary_out != NULL) {
        *summary_out = st.report->summary;
    }
    if (report_out != NULL) {
        *report_out = st.fold.report;
    }
    sc_arena_destroy(&st.run_arena);
    return result;
}
