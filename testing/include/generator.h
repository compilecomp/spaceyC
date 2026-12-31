#ifndef TESTING_GENERATOR_H
#define TESTING_GENERATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"

/*
 * Fuzzing and generated tests (c23-compiler-testing-architecture.md
 * section 12).
 *
 * All generators feed ordinary source files into the same manifest,
 * job, and execution pipeline; the generator layer has no private
 * compiler runner. For every generated testcase the pipeline persists
 * generator name and version, seed, source hash, compiler versions,
 * argument vectors, host metadata, and the failure classification;
 * a generated failure replays without the generator.
 *
 * Campaign policy (recorded in plan.md): fuzz campaigns are LOCAL
 * ONLY. They are too heavy for CI and no CI job runs them; the
 * commit profile runs the harness self tests, the curated corpus,
 * and regressions. scripts/run_fuzz.sh drives bounded local
 * campaigns.
 */

typedef struct Generator Generator;

typedef struct {
    const char *name;        /* registry key, e.g. "custom23" */
    const char *version;     /* generator version string */
    bool (*initialize)(Generator *generator);
    /*
     * Writes one generated source file to output_path. The return
     * value is true when a program was written; a false return is a
     * generator failure (infrastructure class), never a test
     * verdict.
     */
    bool (*generate)(Generator *generator, uint64_t seed,
                     const char *output_path);
    void (*shutdown)(Generator *generator);
    void *implementation;
} GeneratorOps;

struct Generator {
    const GeneratorOps *ops;
};

/*
 * Adapter registry. Adapters for external tools (csmith, yarpgen)
 * detect their executable through the environment (CSMITH, YARPPATH)
 * or the PATH and report available = false with the setup reason
 * when the tool is absent; an unavailable generator fails
 * initialize and the campaign reports a skip with that reason
 * instead of silently passing.
 */
typedef struct {
    const char *name;
    bool available;
    const char *unavailable_reason; /* required when !available */
} GeneratorInfo;

/*
 * In tree generators (implemented in testing/fuzz/):
 *
 * custom23  Structured generator of preprocessing and declaration
 *           constructs the current milestone supports (macro
 *           definitions and invocations, #if arithmetic, paste and
 *           stringize forms, declarations with pointer, array, and
 *           function declarators, typedefs, static_assert literal
 *           forms). Every generated file is valid C23 that must
 *           translate cleanly or be rejected with a diagnostic,
 *           never crash or hang the candidate; -E output is
 *           differentially compared with GCC where the manifest
 *           marks it.
 *
 * rawbytes  Robustness generator: pseudo random byte soup and
 *           structure aware mutations of corpus seeds driven through
 *           -E. The candidate must exit with 0, 1, or 2 (a
 *           diagnostic) within the timeout for every input; a
 *           signal, sanitizer report, or timeout is a crash
 *           classification. Validity is never claimed.
 *
 * emi       Equivalence modulo input: transforms corpus sources
 *           (comment insertion, whitespace reformatting, line
 *           splitting that preserves splice semantics, identifier
 *           renaming outside the preprocessor surface) that must
 *           not change -E token output modulo line structure; a
 *           changed output is a mismatch for investigation.
 *
 * csmith    External adapter (CSMITH environment or PATH). Generated
 *           programs are preprocessing only for the candidate until
 *           code generation exists; GCC runs the full pipeline.
 *
 * yarpgen   External adapter (YARPPATH environment or PATH);
 *           unavailable reasons identical to csmith.
 */
Generator *generator_create(const char *name);
void generator_destroy(Generator *generator);
GeneratorInfo generator_info(const char *name);

/* All registered names, NULL terminated, borrowed. */
const char *const *generator_names(void);

/*
 * Deterministic 64 bit mixer for the in tree generators (splitmix64
 * style, self tested). Every in tree generator derives its stream
 * exclusively from the seed through this mixer so a failure replays
 * from (generator, seed) alone.
 */
uint64_t generator_mix64(uint64_t value);

/*
 * Seed store: one line per archived generated input
 * "generator seed", append only. The loaders (count, last-N) live
 * in testing/fuzz/seed_store.c behind testing/fuzz/fuzz_internal.h;
 * the store is the LOCAL campaign archive the failure reports
 * reference (scripts/run_fuzz.sh maintains it; no CI step reads
 * it).
 */
bool generator_seed_store_append(const char *path, const char *generator,
                                 uint64_t seed);

#endif
