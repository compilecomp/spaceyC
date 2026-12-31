/*
 * testing/fuzz/generator.c — generator registry and shared mixer
 * (c23-compiler-testing-architecture.md section 12; wave 4, task
 * W4-T2).
 *
 * This file owns the public generator.h surface and nothing else:
 *
 *   - generator_create/destroy: the registry over the five names
 *     (custom23, rawbytes, emi, csmith, yarpgen). Each name maps to
 *     the GeneratorOps table defined in its own translation unit
 *     (extern-declared below); unknown names return NULL. Instances
 *     are SINGLE and STATIC (one per name): the harness never needs
 *     two live instances of one generator, and the no-heap rule under
 *     testing/ forbids a heap allocation here. generator_destroy is
 *     therefore a NULL-safe no-op that documents the ownership rule.
 *
 *   - generator_info: delegates to each generator's own info probe
 *     (in-tree generators are always available; the external adapters
 *     resolve their executable through CSMITH / CSMITH_HOME / PATH
 *     and YARPPATH / PATH with a bounded --version probe and report
 *     available = false plus the exact setup reason when the tool is
 *     absent).
 *
 *   - generator_names: the registry order, NULL terminated, borrowed.
 *
 *   - generator_mix64: the DETERMINISM KERNEL for every in-tree
 *     generator (below).
 *
 *   - generator_seed_store_append: one "generator seed" line per
 *     generated failure, append-only, through platform_append_file
 *     (the frozen platform writer; no stdio exists under testing/).
 *
 * Lifecycle contract (documented for the ctest fuzz driver): create
 * installs the ops table and nothing else; the driver calls
 * initialize once before the first generate and treats a false return
 * as a campaign SKIP reported through generator_info (never as a test
 * verdict). generate derives the whole output stream from the seed
 * through generator_mix64, so a failure replays from (generator,
 * seed) alone; no clock, pid, or environment value enters generated
 * bytes.
 *
 * No heap, no stdio, no OS headers; <string.h> is not included
 * because -Iscstd shadows it (same convention as
 * testing/corpus/manifest.c) — byte helpers are local.
 */

#include "testing/include/generator.h"
#include "testing/include/platform.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

/* Renders value as decimal into buffer; returns the digit count
 * (buffer capacity must be at least 20 for uint64_t). */
static size_t gen_u64_decimal(uint64_t value, char *buffer)
{
    char tmp[20];
    size_t digits = 0u;
    size_t out = 0u;

    do {
        tmp[digits++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (digits != 0u) {
        buffer[out++] = tmp[--digits];
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* generator_mix64 — the splitmix64 FINALIZER (documented contract)    */
/* ------------------------------------------------------------------ */

/*
 * Deterministic 64-bit mixer (generator.h documents it as the single
 * source of pseudo-randomness for the in-tree generators). This is
 * the splitmix64 output finalizer, implemented EXACTLY as:
 *
 *     x ^= x >> 30;  x *= 0xbf58476d1ce4e5b9;
 *     x ^= x >> 27;  x *= 0x94d049bb133111eb;
 *     x ^= x >> 31;
 *
 * Self-test vectors (tests/unit/generator_test.c pins them):
 *     mix64(0)                  == 0x0000000000000000  (fixed point)
 *     mix64(1)                  == 0x5692161d100b05e5
 *     mix64(0x9e3779b97f4a7c15) == 0xe220a8397b1dcdaf
 *
 * Properties the generators rely on: zero is a fixed point (a zero
 * seed stays zero — generators mix the seed with per-template salt
 * constants before use), single-bit input differences avalanche
 * across the whole output, and the function is pure integer
 * arithmetic with no host state, so the same seed produces
 * byte-identical files on every machine and every run.
 */
uint64_t generator_mix64(uint64_t value)
{
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    value ^= value >> 31;
    return value;
}

/* ------------------------------------------------------------------ */
/* Ops tables and info probes implemented elsewhere                    */
/* ------------------------------------------------------------------ */

/*
 * Each generator file defines its own `const GeneratorOps
 * <name>_generator_ops` and `GeneratorInfo <name>_generator_info`.
 * The declarations are extern here (not in a shared internal header)
 * so this translation unit compiles standalone; testing/fuzz/
 * fuzz_internal.h re-states the same symbols for its consumers, and
 * the definitions satisfy both.
 */
extern const GeneratorOps custom23_generator_ops;  /* custom23.c */
extern const GeneratorOps rawbytes_generator_ops;  /* rawbytes.c */
extern const GeneratorOps emi_generator_ops;       /* emi.c */
extern const GeneratorOps csmith_generator_ops;    /* csmith_adapter.c */
extern const GeneratorOps yarpgen_generator_ops;   /* yarpgen_adapter.c */

extern GeneratorInfo custom23_generator_info(void);
extern GeneratorInfo rawbytes_generator_info(void);
extern GeneratorInfo emi_generator_info(void);
extern GeneratorInfo csmith_generator_info(void);
extern GeneratorInfo yarpgen_generator_info(void);

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    const GeneratorOps *ops;
    GeneratorInfo (*info)(void);
} GeneratorRegistryEntry;

static const GeneratorRegistryEntry generator_registry[] = {
    { "custom23", &custom23_generator_ops, custom23_generator_info },
    { "rawbytes", &rawbytes_generator_ops, rawbytes_generator_info },
    { "emi", &emi_generator_ops, emi_generator_info },
    { "csmith", &csmith_generator_ops, csmith_generator_info },
    { "yarpgen", &yarpgen_generator_ops, yarpgen_generator_info },
};

#define GENERATOR_COUNT \
    (sizeof(generator_registry) / sizeof(generator_registry[0]))

/* Single static instance per name (see the file header). */
static Generator generator_instances[GENERATOR_COUNT];

static const GeneratorRegistryEntry *registry_find(const char *name)
{
    size_t i;

    if (name == NULL) {
        return NULL;
    }
    for (i = 0u; i < GENERATOR_COUNT; ++i) {
        size_t j = 0u;

        while (name[j] != '\0' && generator_registry[i].name[j] == name[j]) {
            ++j;
        }
        if (name[j] == '\0' && generator_registry[i].name[j] == '\0') {
            return &generator_registry[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Public registry surface                                             */
/* ------------------------------------------------------------------ */

Generator *generator_create(const char *name)
{
    const GeneratorRegistryEntry *entry = registry_find(name);
    size_t index;

    if (entry == NULL) {
        return NULL; /* unknown generator name is a caller error */
    }
    index = (size_t)(entry - generator_registry);
    generator_instances[index].ops = entry->ops;
    /*
     * initialize is NOT called here: the driver calls it once and
     * reports a skip with generator_info's reason when it returns
     * false (the csmith/yarpgen probes spawn a bounded --version
     * process; doing that inside create would hide the skip channel).
     */
    return &generator_instances[index];
}

void generator_destroy(Generator *generator)
{
    /*
     * Instances are registry-owned statics and external adapters hold
     * their resolution in their own static storage (scstd arenas are
     * owned by per-call state), so destroy only detaches. Kept in the
     * frozen API so drivers can pair every create symmetrically.
     */
    if (generator != NULL) {
        generator->ops = NULL;
    }
}

GeneratorInfo generator_info(const char *name)
{
    const GeneratorRegistryEntry *entry = registry_find(name);

    if (entry == NULL) {
        GeneratorInfo missing;

        missing.name = name;
        missing.available = false;
        missing.unavailable_reason = "unknown generator name";
        return missing;
    }
    return entry->info();
}

const char *const *generator_names(void)
{
    static const char *const names[GENERATOR_COUNT + 1u] = {
        "custom23", "rawbytes", "emi", "csmith", "yarpgen", NULL
    };

    return names;
}

/* ------------------------------------------------------------------ */
/* Seed store append                                                   */
/* ------------------------------------------------------------------ */

/*
 * One line per generated failure, exactly "generator seed\n"
 * (generator.h): the store is append-only, parsed back by
 * testing/fuzz/seed_store.c (count + last-N loader). The line is
 * assembled in a bounded stack buffer (32-byte name window, 20-digit
 * uint64 window, separators) and written with platform_append_file;
 * no stdio touches the file.
 */
bool generator_seed_store_append(const char *path, const char *generator,
                                 uint64_t seed)
{
    char line[64];
    size_t used = 0u;
    size_t i;

    if (path == NULL || generator == NULL) {
        return false;
    }
    /*
     * A name longer than the window, or containing whitespace, would
     * corrupt the one-record-per-line format (the loader splits on
     * the first blank); refuse instead of writing a broken store.
     */
    i = 0u;
    while (generator[i] != '\0') {
        char c = generator[i];

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            return false;
        }
        if (i >= 32u || used + 1u >= sizeof(line)) {
            return false;
        }
        line[used++] = c;
        ++i;
    }
    if (used == 0u) {
        return false; /* empty generator name cannot be parsed back */
    }
    line[used++] = ' ';
    used += gen_u64_decimal(seed, &line[used]);
    if (used + 1u >= sizeof(line)) {
        return false; /* cannot happen (20 digits max); stays checked */
    }
    line[used++] = '\n';
    return platform_append_file(path, line, used);
}
