/*
 * Config unit tests (testing/core/config.c; architecture section 16;
 * ctest.h contract). Small SC_Arena per test; string literals only.
 */

#include "testing/core/ct_internal.h"

#include "scstd/arena.h"
#include "test_harness.h"

#include <stddef.h>

static char cfg_arg0[] = "run";
static char cfg_arg1[] = "--jobs";
static char cfg_arg2[] = "3";
static char cfg_opt[] = "--opt";
static char cfg_bad[] = "--nope";
static char cfg_seed[] = "--seed";
static char cfg_num[] = "12345";
static char cfg_with[] = "--with";
static char cfg_clang[] = "clang";
static char cfg_without[] = "--without";
static char cfg_gcc[] = "gcc";
static char cfg_serial[] = "--serial";
static char cfg_help[] = "--help";

static int cfg_run(char *argv[], int argc, CtConfig *out,
                   char **usage_out, SC_Arena *arena)
{
    return config_load(argc, argv, out, usage_out, arena);
}

static void config_defaults(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[1];

    argv[0] = cfg_arg0;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(cfg_run(argv, 1, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT(config.command == CT_COMMAND_RUN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)config.jobs, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)config.default_timeout_ms, 10000u);
    SC_TEST_ASSERT(config.suite_filter == NULL);
    SC_TEST_ASSERT(config.compilers[0] && config.compilers[1] &&
                   config.compilers[2]);
    SC_TEST_ASSERT(config.only_opt == CT_OPT_ALL);
    SC_TEST_ASSERT_EQ_U64(config.fuzz_iterations, 100u);
    SC_TEST_ASSERT(usage == NULL);
    sc_arena_destroy(&arena);
}

static void config_parses_values(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[6];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_arg1;
    argv[2] = cfg_arg2;
    argv[3] = cfg_seed;
    argv[4] = cfg_num;
    argv[5] = cfg_opt;
    SC_TEST_ASSERT(cfg_run(argv, 5, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT_EQ_U64((uint64_t)config.jobs, 3u);
    SC_TEST_ASSERT_EQ_U64(config.fuzz_seed, 12345u);
    sc_arena_destroy(&arena);
}

static void config_serial_implies_one_job(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[2];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_serial;
    SC_TEST_ASSERT(cfg_run(argv, 2, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT_EQ_U64((uint64_t)config.jobs, 1u);
    sc_arena_destroy(&arena);
}

static void config_opt_levels(void)
{
    SC_Arena arena;
    char *argv[3];
    static char spellings[][4] = { "O0", "O1", "O2", "O3", "OS" };
    size_t i;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_opt;
    for (i = 0u; i < 5u; ++i) {
        CtConfig config;
        char *usage = NULL;

        argv[2] = spellings[i];
        SC_TEST_ASSERT(cfg_run(argv, 3, &config, &usage, &arena) == 0);
        SC_TEST_ASSERT(config.only_opt == (OptimizationLevel)i);
    }
    sc_arena_destroy(&arena);
}

static void config_with_without(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[3];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_without;
    argv[2] = cfg_clang;
    SC_TEST_ASSERT(cfg_run(argv, 3, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT(!config.compilers[COMPILER_CLANG]);
    SC_TEST_ASSERT(config.compilers[COMPILER_CANDIDATE]);
    argv[1] = cfg_with;
    argv[2] = cfg_gcc;
    SC_TEST_ASSERT(cfg_run(argv, 3, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT(config.compilers[COMPILER_GCC]);
    sc_arena_destroy(&arena);
}

static void config_rejects_unknown(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[2];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_bad;
    SC_TEST_ASSERT(cfg_run(argv, 2, &config, &usage, &arena) == 2);
    SC_TEST_ASSERT(usage != NULL);
    sc_arena_destroy(&arena);
}

static void config_missing_value(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[2];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_arg1; /* --jobs with no value */
    SC_TEST_ASSERT(cfg_run(argv, 2, &config, &usage, &arena) == 2);
    SC_TEST_ASSERT(usage != NULL);
    sc_arena_destroy(&arena);
}

static void config_help(void)
{
    SC_Arena arena;
    CtConfig config;
    char *usage = NULL;
    char *argv[2];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    argv[0] = cfg_arg0;
    argv[1] = cfg_help;
    SC_TEST_ASSERT(cfg_run(argv, 2, &config, &usage, &arena) == 0);
    SC_TEST_ASSERT(usage != NULL);
    SC_TEST_ASSERT(ct_cstr_contains(usage, "commands:"));
    sc_arena_destroy(&arena);
}

const SC_Test sc_config_test_table[] = {
    {"config/defaults", config_defaults},
    {"config/parses_values", config_parses_values},
    {"config/serial_implies_one_job", config_serial_implies_one_job},
    {"config/opt_levels", config_opt_levels},
    {"config/with_without", config_with_without},
    {"config/rejects_unknown", config_rejects_unknown},
    {"config/missing_value", config_missing_value},
    {"config/help", config_help},
};

const size_t sc_config_test_table_count =
    sizeof(sc_config_test_table) / sizeof(sc_config_test_table[0]);
