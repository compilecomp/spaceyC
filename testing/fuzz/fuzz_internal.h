#ifndef TESTING_FUZZ_FUZZ_INTERNAL_H
#define TESTING_FUZZ_FUZZ_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "testing/include/test_types.h"

/*
 * testing/fuzz/fuzz_internal.h — shared surface of the fuzz layer
 * (wave 4, task W4-T2). Not part of testing/include: these entry
 * points serve the ctest fuzz driver, the replay path, and the self
 * tests (tests/unit/generator_test.c); the frozen public contract
 * stays in testing/include/generator.h.
 *
 * The registry itself (generator.c) declares each generator's
 * `const GeneratorOps <name>_generator_ops` and
 * `GeneratorInfo <name>_generator_info(void)` externally; this header
 * adds the cross-file surface that is not reachable through
 * generator.h:
 *   - ct_fuzz_replay_once: replay one recorded input through the
 *     candidate adapter and classify (below);
 *   - the seed store reader (append/count/last-N) over the
 *     "generator seed" line format written by
 *     generator_seed_store_append;
 *   - the emi transform core and its token-equality normalizer,
 *     shared between the generator and its self test.
 */

/* ------------------------------------------------------------------ */
/* Replay                                                              */
/* ------------------------------------------------------------------ */

/*
 * Writes source (len bytes) into scratch_dir (created when missing)
 * as "replay_input.c", runs the CANDIDATE adapter (compiler.h; env
 * CTEST_CC override, build/spaceyc default) twice — once in
 * preprocess-only mode (-E) and once in syntax-check mode
 * (-fsyntax-only) — and classifies the observation:
 *
 *   TEST_STATUS_PASS        both runs exited with a code in {0, 1, 2}
 *                           (clean or diagnosed) within the timeout —
 *                           the fuzz contract holds for this input;
 *   TEST_STATUS_FAIL        a run exited with a code outside {0, 1,
 *                           2} (for the candidate: usage=1 and
 *                           resource-error=3 are distinguishable
 *                           classes; a resource exit on ordinary
 *                           input is a genuine finding);
 *   TEST_STATUS_TIMEOUT     a run exceeded the timeout;
 *   TEST_STATUS_CRASH       a run died by signal;
 *   TEST_STATUS_INFRA_ERROR the candidate adapter is unavailable, or
 *                           the scratch could not be prepared.
 *
 * message_out receives a bounded, NUL terminated classification
 * summary (both exit codes, or the reason); cap is its capacity
 * (cap == 0 writes nothing). status_out is always written when
 * non-NULL.
 *
 * Returns true when a classification was produced (including
 * INFRA_ERROR). False is a caller error only: NULL source with a
 * nonzero len, NULL scratch_dir, or a scratch file that could not be
 * written. The function spawns nothing but the candidate; the caller
 * owns the candidate's environment.
 *
 * No heap, no stdio: results ride per-call arenas inside the
 * compiler adapter; the message is rendered into the caller buffer.
 */
bool ct_fuzz_replay_once(const char *source, size_t len,
                         const char *scratch_dir,
                         TestStatus *status_out,
                         char *message_out, size_t cap);

/* ------------------------------------------------------------------ */
/* Seed store                                                          */
/* ------------------------------------------------------------------ */

/*
 * One parsed record of the seed archive: "generator seed" per line,
 * written by generator_seed_store_append (generator.h owns the
 * format). The generator name is arena copied by the loaders below.
 */
typedef struct {
    const char *generator;
    uint64_t seed;
} CtSeedRecord;

/*
 * Appends one record. The line format is owned by the public
 * generator.h entry point; this declaration exists so callers of the
 * reader do not depend on generator.h for writes. Returns false on
 * argument or I/O errors.
 */
bool ct_seed_store_append(const char *path, const char *generator,
                          uint64_t seed);

/*
 * Counts records: every non-empty line of the archive (a missing file
 * is an empty store, count 0). Blank lines never occur in a store
 * written through the append entry points.
 */
size_t ct_seed_store_count(const char *path);

/*
 * Loads the LAST count records (fewer when the store is shorter) into
 * an arena-owned array; records_out/records_count_out are always
 * written on true. Lines that do not match the "generator seed"
 * format are skipped and counted through malformed_out (never
 * silently; the count is visible to the caller).
 *
 * Returns false on I/O errors or arena exhaustion. A missing file
 * loads zero records and returns true.
 */
bool ct_seed_store_load_last(const char *path, size_t count,
                             CtSeedRecord **records_out,
                             size_t *records_count_out,
                             size_t *malformed_out, void *arena);

/* ------------------------------------------------------------------ */
/* emi transform core (shared with tests/unit/generator_test.c)        */
/* ------------------------------------------------------------------ */

/*
 * Transforms source (len bytes) into an arena-owned copy: the same
 * token-preserving edit set the emi generator applies (comments,
 * whitespace reformatting, blank lines, whitespace-boundary splices).
 * The FIRST edit always changes bytes (blank-line insertion), so the
 * result differs from the input. A final self-check against
 * emi_token_equal guards the generator: on mismatch the call returns
 * false and writes nothing — a generator defect, never a test
 * verdict. arena is a caller-owned SC_Arena.
 */
bool emi_transform_source(const char *source, size_t len,
                          uint64_t seed, char **out_data,
                          size_t *out_len, void *arena);

/*
 * Token equality under whitespace normalization: non-whitespace runs
 * compared exactly; whitespace runs dropped; line and block comments
 * dropped as if whitespace; backslash-newline pairs splice without
 * breaking the run they sit inside; string and character literals
 * compared byte-wise.
 */
bool emi_token_equal(const char *a, size_t alen,
                     const char *b, size_t blen);

/*
 * Corpus 0 of the emi generator (borrowed, NUL terminated): the
 * shared fixture the self test transforms. len_out receives the
 * length (may be NULL).
 */
const char *emi_test_corpus(size_t *len_out);

#endif
