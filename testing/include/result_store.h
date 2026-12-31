#ifndef TESTING_RESULT_STORE_H
#define TESTING_RESULT_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"

/*
 * Results, artifacts, failure management, and reduction
 * (c23-compiler-testing-architecture.md sections 13, 14).
 *
 * Storage model: an append only JSONL stream of job results under
 * artifacts/runs/<run-id>/results.jsonl plus run.json, and a
 * filesystem failure record under artifacts/failures/<failure-id>/
 * holding original.c, failure.json, and per compiler logs. The
 * storage layer persists and reads; it never decides whether a
 * compiler is correct (architecture section 3).
 */

/* ------------------------------------------------------------------ */
/* Run records                                                         */
/* ------------------------------------------------------------------ */

/*
 * One JSONL result record, arena owned by the store's caller:
 *   {"run_id":"...","job_id":N,"test_id":"...","compiler":"...",
 *    "optimization":"O2","status":"PASS",
 *    "compiler_exit_code":0,"program_exit_code":0,
 *    "duration_ms":14,"failure_id":null,"skip_reason":null}
 * JSON string escaping is centralized in jsonl.c and self tested.
 */
typedef struct {
    const char *run_id;
    uint64_t job_id;
    TestResult result;
} RunRecord;

typedef struct ResultStore ResultStore;

/*
 * Creates a store for one run: artifacts_root/runs/<run-id>/
 * (created recursively). run_id is arena copied by the caller.
 * Writes run.json with the provenance fields supplied (repository
 * commit, host description, compiler versions; all may be NULL when
 * unknown and are recorded as null). Returns NULL when the workspace
 * cannot be created.
 */
ResultStore *result_store_create(const char *artifacts_root,
                                 const char *run_id,
                                 const char *repo_commit,
                                 const char *host_description,
                                 const char *compiler_versions);
void result_store_destroy(ResultStore *store);

/* Appends one record to results.jsonl. */
bool result_store_append(ResultStore *store, const RunRecord *record);

/* Number of records appended. */
size_t result_store_count(const ResultStore *store);

/* ------------------------------------------------------------------ */
/* Failure records                                                     */
/* ------------------------------------------------------------------ */

/*
 * A recorded failure. confirmed distinguishes a reported observation
 * from a verified compiler defect; minimized records keep both the
 * original and the minimized source (architecture section 13: never
 * promote an unresolved mismatch to a confirmed regression merely
 * because it minimized).
 */
typedef struct {
    char failure_id[64];   /* "failure-<epochms>-<seq>" */
    char test_id[256];     /* the failing test's id ("" if none) */
    FailureClass classification;
    CompilerKind compiler;
    OptimizationLevel optimization;
    TestStatus observed;
    bool confirmed;
    bool minimized;
    char generator[64];    /* "" for curated tests; the generator name
                              for fuzz failures (the per-input seed
                              reproduces the file) */
    uint64_t seed;
    char skip_like_reason[512]; /* human summary of the observation */
} FailureRecord;

typedef struct FailureStore FailureStore;

FailureStore *failure_store_create(const char *artifacts_root);
void failure_store_destroy(FailureStore *store);

/*
 * Records one failure and returns its id (store lifetime). Copies
 * original_source into the failure directory as original.c, writes
 * failure.json, and writes the per compiler logs (candidate.log,
 * gcc.log, clang.log) for non NULL entries. The record remains
 * replayable without any generator.
 */
const char *failure_store_record(FailureStore *store,
                                 const FailureRecord *record,
                                 const char *original_source,
                                 const char *candidate_log,
                                 const char *gcc_log,
                                 const char *clang_log);

/*
 * Loads one failure record by id for replay/reduce: fills record and
 * returns the arena copied original.c contents (original_out; NUL
 * terminated for display, but the BYTE LENGTH is returned through
 * original_size_out — review board W4-R4 F6: rawbytes soup inputs
 * contain 0x00 and a cstr-length consumer truncated them, breaking
 * exact replay). False when the id is unknown or unreadable.
 */
bool failure_store_load(FailureStore *store, const char *failure_id,
                        FailureRecord *record_out,
                        char **original_out, size_t *original_size_out,
                        void *arena);

/* Marks a record minimized and stores the minimized source. */
bool failure_store_set_minimized(FailureStore *store,
                                 const char *failure_id,
                                 const char *minimized_source);

/* Iterates recorded failure ids (sorted); returns false at the end. */
bool failure_store_list(FailureStore *store, size_t *cursor,
                        const char **id_out);

/* ------------------------------------------------------------------ */
/* Reduction                                                           */
/* ------------------------------------------------------------------ */

/*
 * Delta debugging reducer (architecture section 13). The predicate
 * answers whether a candidate source still reproduces the target
 * failure; the reducer verifies it after every accepted reduction,
 * never modifies the input file, records a reduction log, and keeps
 * both original and minimized sources. Reduction never classifies:
 * it changes bytes, not verdicts.
 */
typedef struct {
    bool (*accept)(const char *candidate_source, size_t length,
                   void *context);
    void *context;
} ReductionPredicate;

/*
 * Reduces input_path (preserved unchanged) into output_path by
 * line oriented then character oriented delta debugging under the
 * predicate. Returns true when output_path was written (a reduction
 * the predicate accepted); false when no reduction was accepted
 * (output_path then holds a copy of the original) or on I/O error.
 * max_passes bounds the work (the fuzzer driver's timeout policy
 * owns this bound); 0 selects a default of 32 passes.
 */
bool reduce_testcase(const char *input_path, const char *output_path,
                     const ReductionPredicate *predicate,
                     uint32_t max_passes);

#endif
