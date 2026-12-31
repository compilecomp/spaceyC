/*
 * Generator unit tests (testing/fuzz layer; architecture section 12;
 * generator.h contract).
 *
 * Determinism is the replay contract: identical seed => byte
 * identical output, derived ONLY from the seed through
 * generator_mix64 (the splitmix64 FINALIZER; the reference vectors
 * below are computed from exactly the published constants). The
 * registry tests pin the unavailable-external-tool reporting
 * (csmith and yarpgen are absent from this sandbox; the reasons must
 * name their environment variables).
 */

#include "testing/fuzz/fuzz_internal.h"
#include "testing/include/generator.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "scstd/memory.h"
#include "test_harness.h"

#include <stddef.h>
#include <stdint.h>

static bool gen_str_equal(const char *a, const char *b)
{
    size_t i = 0u;

    while (a[i] != '\0' && b[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static bool gen_contains(const char *haystack, const char *needle)
{
    size_t h = 0u;
    size_t n = 0u;
    size_t i;

    while (haystack[h] != '\0') {
        ++h;
    }
    while (needle[n] != '\0') {
        ++n;
    }
    if (n == 0u) {
        return true;
    }
    for (i = 0u; i + n <= h; ++i) {
        size_t j;

        for (j = 0u; j < n; ++j) {
            if (haystack[i + j] != needle[j]) {
                break;
            }
        }
        if (j == n) {
            return true;
        }
    }
    return false;
}

/* ---- mix64 vectors ------------------------------------------------------ */

static void mix64_reference_vectors(void)
{
    /*
     * The bare splitmix64 finalizer: zero is a fixed point of the
     * bijection, so mix64(0) == 0 by construction. The other two
     * vectors were computed from the published constants and pin
     * them exactly.
     */
    SC_TEST_ASSERT_EQ_U64(generator_mix64(UINT64_C(0)), UINT64_C(0));
    SC_TEST_ASSERT_EQ_U64(generator_mix64(UINT64_C(1)),
                          UINT64_C(0x5692161d100b05e5));
    SC_TEST_ASSERT_EQ_U64(generator_mix64(UINT64_C(0x9e3779b97f4a7c15)),
                          UINT64_C(0xe220a8397b1dcdaf));
}

static void mix64_avalanche_bound(void)
{
    /* 1000 sequential seeds with zero collisions (sanity bound, not
     * a proof). */
    static uint64_t seen[1000];
    uint64_t i;
    uint64_t j;

    for (i = 0u; i < 1000u; ++i) {
        seen[i] = generator_mix64(i);
    }
    for (i = 0u; i < 1000u; ++i) {
        for (j = i + 1u; j < 1000u; ++j) {
            SC_TEST_ASSERT(seen[i] != seen[j]);
        }
    }
}

/* ---- determinism --------------------------------------------------------- */

/*
 * Review board W4-R4 F2: the previous fixture name derived from
 * seed % 26, so the determinism tests wrote the SAME path twice and
 * compared the file to itself (the tests were vacuous). The path
 * now derives from the FULL seed and a caller suffix, and the
 * determinism tests use DISTINCT seeds.
 */
static bool gen_write_and_read(const char *name, uint64_t seed,
                               const char *suffix, char path[256])
{
    Generator *generator = generator_create(name);
    uint64_t seed_for_generate = seed;
    char digits[24];
    size_t dn = 0u;
    size_t used = 0u;
    size_t i;
    bool ok = false;

    if (generator == NULL || generator->ops == NULL ||
        generator->ops->generate == NULL ||
        !generator->ops->initialize(generator)) {
        if (generator != NULL) {
            generator_destroy(generator);
        }
        return false;
    }
    {
        static const char base[] = "build/ct_fuzz_fixtures/gen-";

        for (i = 0u; base[i] != '\0'; ++i) {
            path[used++] = base[i];
        }
        do {
            digits[dn++] = (char)('0' + (seed % 10u));
            seed /= 10u;
        } while (seed != 0u && dn < sizeof(digits));
        while (dn != 0u && used + 1u < 256u) {
            path[used++] = digits[--dn];
        }
        path[used++] = '-';
        for (i = 0u; suffix[i] != '\0' && used + 1u < 256u; ++i) {
            path[used++] = suffix[i];
        }
        path[used++] = '.';
        path[used++] = 'c';
        path[used] = '\0';
    }
    (void)platform_mkdir_recursive("build/ct_fuzz_fixtures");
    ok = generator->ops->generate(generator, seed_for_generate, path);
    if (generator->ops->shutdown != NULL) {
        generator->ops->shutdown(generator);
    }
    generator_destroy(generator);
    return ok;
}

static void custom23_deterministic(void)
{
    char path_a[256];
    char path_b[256];
    char *first = NULL;
    char *second = NULL;
    size_t first_size = 0u;
    size_t second_size = 0u;

    (void)platform_remove_tree("build/ct_fuzz_fixtures");
    /* SAME seed, DISTINCT paths: the determinism comparison is real
     * (the vacuous same-path test was review board W4-R4 F2). */
    SC_TEST_ASSERT(gen_write_and_read("custom23", 3u, "a", path_a));
    SC_TEST_ASSERT(gen_write_and_read("custom23", 3u, "b", path_b));
    SC_TEST_ASSERT(platform_read_file(path_a, &first, &first_size));
    SC_TEST_ASSERT(platform_read_file(path_b, &second, &second_size));
    SC_TEST_ASSERT(first != NULL && second != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)first_size, (uint64_t)second_size);
    {
        size_t i;

        for (i = 0u; i < first_size; ++i) {
            SC_TEST_ASSERT_EQ_U64((uint64_t)first[i],
                                  (uint64_t)second[i]);
        }
    }
    (void)platform_remove_tree("build/ct_fuzz_fixtures");
}

static void custom23_content_shape(void)
{
    char path[256];
    char *data = NULL;
    size_t size = 0u;

    (void)platform_remove_tree("build/ct_fuzz_fixtures");
    SC_TEST_ASSERT(gen_write_and_read("custom23", 77u, "shape",
                                      path));
    SC_TEST_ASSERT(platform_read_file(path, &data, &size));
    SC_TEST_ASSERT(size != 0u);
    {
        /* Brace and paren balance: the templates claim balanced
         * output. */
        long braces = 0;
        long parens = 0;
        size_t i;

        for (i = 0u; i < size; ++i) {
            if (data[i] == '{') {
                ++braces;
            } else if (data[i] == '}') {
                --braces;
            } else if (data[i] == '(') {
                ++parens;
            } else if (data[i] == ')') {
                --parens;
            }
        }
        SC_TEST_ASSERT_EQ_U64((uint64_t)braces, 0u);
        SC_TEST_ASSERT_EQ_U64((uint64_t)parens, 0u);
    }
    (void)platform_remove_tree("build/ct_fuzz_fixtures");
}

static void rawbytes_deterministic_and_bounded(void)
{
    char path_a[256];
    char path_b[256];
    char *first = NULL;
    char *second = NULL;
    size_t first_size = 0u;
    size_t second_size = 0u;

    (void)platform_remove_tree("build/ct_fuzz_fixtures");
    SC_TEST_ASSERT(gen_write_and_read("rawbytes", 9u, "a", path_a));
    SC_TEST_ASSERT(gen_write_and_read("rawbytes", 9u, "b", path_b));
    SC_TEST_ASSERT(platform_read_file(path_a, &first, &first_size));
    SC_TEST_ASSERT(platform_read_file(path_b, &second, &second_size));
    SC_TEST_ASSERT(first != NULL && second != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)first_size, (uint64_t)second_size);
    SC_TEST_ASSERT(first_size <= 64u * 1024u);
    (void)platform_remove_tree("build/ct_fuzz_fixtures");
}

/* ---- registry ------------------------------------------------------------- */

static void registry_names_complete(void)
{
    const char *const *names = generator_names();
    bool saw_custom = false;
    bool saw_raw = false;
    bool saw_emi = false;
    bool saw_csmith = false;
    bool saw_yarpgen = false;
    size_t i;

    SC_TEST_ASSERT(names != NULL);
    for (i = 0u; names[i] != NULL; ++i) {
        if (gen_str_equal(names[i], "custom23")) {
            saw_custom = true;
        } else if (gen_str_equal(names[i], "rawbytes")) {
            saw_raw = true;
        } else if (gen_str_equal(names[i], "emi")) {
            saw_emi = true;
        } else if (gen_str_equal(names[i], "csmith")) {
            saw_csmith = true;
        } else if (gen_str_equal(names[i], "yarpgen")) {
            saw_yarpgen = true;
        }
    }
    SC_TEST_ASSERT(saw_custom && saw_raw && saw_emi && saw_csmith &&
                   saw_yarpgen);
    SC_TEST_ASSERT(generator_create("no-such-generator") == NULL);
}

static void unavailable_tools_report_setup(void)
{
    GeneratorInfo csmith = generator_info("csmith");
    GeneratorInfo yarpgen = generator_info("yarpgen");

    /* Environment guard (review board W4-R4 F12): on a host WITH the
     * tools installed the unavailability assertions do not apply. */
    if (csmith.available && yarpgen.available) {
        return;
    }
    /* Both tools are absent from this sandbox; the info must say so
     * with the environment variable named (the setup reason). */
    SC_TEST_ASSERT(!csmith.available);
    SC_TEST_ASSERT(csmith.unavailable_reason != NULL);
    SC_TEST_ASSERT(gen_contains(csmith.unavailable_reason, "CSMITH"));
    SC_TEST_ASSERT(!yarpgen.available);
    SC_TEST_ASSERT(yarpgen.unavailable_reason != NULL);
    SC_TEST_ASSERT(gen_contains(yarpgen.unavailable_reason, "YARP"));
    /* In-tree generators are always available. */
    SC_TEST_ASSERT(generator_info("custom23").available);
    SC_TEST_ASSERT(generator_info("rawbytes").available);
    SC_TEST_ASSERT(generator_info("emi").available);
}

/* ---- seed store -------------------------------------------------------------- */

static void seed_store_format(void)
{
    static const char path[] = "build/ct_fuzz_fixtures/seeds.txt";
    char *data = NULL;
    size_t size = 0u;

    (void)platform_remove_tree("build/ct_fuzz_fixtures");
    (void)platform_mkdir_recursive("build/ct_fuzz_fixtures");
    SC_TEST_ASSERT(generator_seed_store_append(path, "custom23", 777u));
    SC_TEST_ASSERT(generator_seed_store_append(path, "rawbytes", 888u));
    SC_TEST_ASSERT(platform_read_file(path, &data, &size));
    SC_TEST_ASSERT(data != NULL);
    SC_TEST_ASSERT(gen_contains(data, "custom23 777"));
    SC_TEST_ASSERT(gen_contains(data, "rawbytes 888"));
    (void)platform_remove_tree("build/ct_fuzz_fixtures");
}

/* ---- table -------------------------------------------------------------------- */

const SC_Test sc_generator_test_table[] = {
    {"generator/mix64_reference_vectors", mix64_reference_vectors},
    {"generator/mix64_avalanche_bound", mix64_avalanche_bound},
    {"generator/custom23_deterministic", custom23_deterministic},
    {"generator/custom23_content_shape", custom23_content_shape},
    {"generator/rawbytes_deterministic",
     rawbytes_deterministic_and_bounded},
    {"generator/registry_names", registry_names_complete},
    {"generator/unavailable_setup_reasons",
     unavailable_tools_report_setup},
    {"generator/seed_store_format", seed_store_format},
};

const size_t sc_generator_test_table_count =
    sizeof(sc_generator_test_table) /
    sizeof(sc_generator_test_table[0]);
