/*
 * testing/core/config.c — CLI configuration parsing
 * (architecture section 16; ctest.h contract).
 *
 * Numbers parse through a local decimal scanner (no strtol: the
 * grep-visible audit rule bans hidden libc behavior). A usage error
 * returns 2 with an arena message; nothing prints here.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include "testing/include/platform.h"

#include <stddef.h>

/* ---- local number parsing -------------------------------------------- */

static bool ct_parse_u64(const char *text, uint64_t *out)
{
    uint64_t value = 0u;

    if (text == NULL || *text == '\0') {
        return false;
    }
    while (*text != '\0') {
        unsigned digit;

        if (*text < '0' || *text > '9') {
            return false;
        }
        digit = (unsigned)(*text - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = value * 10u + digit;
        ++text;
    }
    *out = value;
    return true;
}

/* ---- usage text -------------------------------------------------------- */

static const char ct_usage[] =
    "usage: ctest <command> [options]\n"
    "\n"
    "commands:\n"
    "  list                 list discovered tests (no execution)\n"
    "  discover             show what discovery finds under --root\n"
    "  run                  compile and run the selected tests\n"
    "  diff                 run plus forced differential comparison"
    " (agreement counts, never a percentage)\n"
    "  fuzz                 run a generated-input campaign\n"
    "  replay               rerun a recorded failure and report"
    " whether it reproduces\n"
    "  reduce               minimize a reproducing recorded failure\n"
    "  report               re-render the most recent stored run\n"
    "\n"
    "options:\n"
    "  --suite NAME         restrict to one suite name\n"
    "  --category NAME      restrict to one category\n"
    "  --test ID            restrict to one test id\n"
    "  --generator NAME     fuzz generator (custom23, rawbytes, emi,"
    " csmith, yarpgen)\n"
    "  --iterations N       fuzz iterations (default 100)\n"
    "  --seed N             fuzz seed (default: derived from the"
    " clock)\n"
    "  --failure ID         replay/reduce: the recorded failure id\n"
    "  --format FMT         report format: terminal, json, junit,"
    " markdown\n"
    "  --jobs N             worker bound (default 4; 1 = serial)\n"
    "  --serial             identical to --jobs 1\n"
    "  --timeout-ms N       per-process timeout (default 10000)\n"
    "  --artifacts PATH     artifacts root (default artifacts)\n"
    "  --root PATH          suite discovery root (default .)\n"
    "  --with WHICH         enable candidate, gcc, or clang\n"
    "  --without WHICH      disable candidate, gcc, or clang\n"
    "  --opt LEVEL          restrict to one level: O0 O1 O2 O3 OS\n"
    "  --help               this text\n";

/* ---- helpers ------------------------------------------------------------ */

static bool ct_is_command(const char *word, CtCommand *out)
{
    static const struct {
        const char *name;
        CtCommand command;
    } table[] = {
        { "list", CT_COMMAND_LIST },
        { "discover", CT_COMMAND_DISCOVER },
        { "run", CT_COMMAND_RUN },
        { "diff", CT_COMMAND_DIFF },
        { "fuzz", CT_COMMAND_FUZZ },
        { "replay", CT_COMMAND_REPLAY },
        { "reduce", CT_COMMAND_REDUCE },
        { "report", CT_COMMAND_REPORT },
    };
    size_t i;

    for (i = 0u; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (ct_cstr_equal(word, table[i].name)) {
            *out = table[i].command;
            return true;
        }
    }
    return false;
}

static bool ct_parse_compiler_word(const char *word, CompilerKind *out)
{
    if (ct_cstr_equal(word, "candidate")) {
        *out = COMPILER_CANDIDATE;
        return true;
    }
    if (ct_cstr_equal(word, "gcc")) {
        *out = COMPILER_GCC;
        return true;
    }
    if (ct_cstr_equal(word, "clang")) {
        *out = COMPILER_CLANG;
        return true;
    }
    return false;
}

static bool ct_parse_format(const char *word, CtReportFormat *out)
{
    if (ct_cstr_equal(word, "terminal")) {
        *out = CT_REPORT_TERMINAL;
        return true;
    }
    if (ct_cstr_equal(word, "json")) {
        *out = CT_REPORT_JSON;
        return true;
    }
    if (ct_cstr_equal(word, "junit")) {
        *out = CT_REPORT_JUNIT;
        return true;
    }
    if (ct_cstr_equal(word, "markdown")) {
        *out = CT_REPORT_MARKDOWN;
        return true;
    }
    return false;
}

/* ---- config_load --------------------------------------------------------- */

int config_load(int argc, char **argv, CtConfig *config_out,
                char **usage_out, void *arena)
{
    CtConfig config;
    int i = 0;
    bool want_help = false;

    if (config_out == NULL || usage_out == NULL || arena == NULL) {
        return 2;
    }
    *usage_out = NULL;

    /* Defaults (the frozen contract). */
    config.command = CT_COMMAND_NONE;
    config.suite_filter = NULL;
    config.category_filter = NULL;
    config.test_filter = NULL;
    config.generator = "custom23";
    config.fuzz_iterations = 100u;
    config.fuzz_seed = UINT64_MAX; /* the unset sentinel; any other
                                    * value (including 0) is an
                                    * explicit seed */
    config.failure_id = NULL;
    config.report_format = CT_REPORT_TERMINAL;
    config.jobs = 4u;
    config.default_timeout_ms = 10000u;
    config.artifacts_root = "artifacts";
    config.repo_root = ".";
    config.compilers[0] = true;
    config.compilers[1] = true;
    config.compilers[2] = true;
    config.only_opt = CT_OPT_ALL;

#define CT_USAGE_FAIL(message_text)                                  \
    do {                                                             \
        *usage_out = ct_strdup(arena, (message_text));               \
        return 2;                                                    \
    } while (0)

#define CT_NEED_VALUE(option_text)                                   \
    do {                                                             \
        if (i + 1 >= argc) {                                         \
            CT_USAGE_FAIL("ctest: " option_text " requires a value"); \
        }                                                            \
        ++i;                                                         \
    } while (0)

    if (i < argc && !ct_is_command(argv[i], &config.command)) {
        CT_USAGE_FAIL("ctest: unknown command");
    }
    ++i;

    for (; i < argc; ++i) {
        const char *opt = argv[i];

        if (ct_cstr_equal(opt, "--help")) {
            want_help = true;
            continue;
        }
        if (ct_cstr_equal(opt, "--suite")) {
            CT_NEED_VALUE("--suite");
            config.suite_filter = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--category")) {
            CT_NEED_VALUE("--category");
            config.category_filter = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--test")) {
            CT_NEED_VALUE("--test");
            config.test_filter = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--generator")) {
            CT_NEED_VALUE("--generator");
            config.generator = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--iterations")) {
            CT_NEED_VALUE("--iterations");
            if (!ct_parse_u64(argv[i], &config.fuzz_iterations) ||
                config.fuzz_iterations == 0u) {
                CT_USAGE_FAIL("ctest: --iterations needs a positive"
                              " number (review board W4-R3 F5: a zero"
                              " campaign was a vacuous success)");
            }
            continue;
        }
        if (ct_cstr_equal(opt, "--seed")) {
            CT_NEED_VALUE("--seed");
            if (!ct_parse_u64(argv[i], &config.fuzz_seed)) {
                CT_USAGE_FAIL("ctest: --seed needs a number");
            }
            continue;
        }
        if (ct_cstr_equal(opt, "--failure")) {
            CT_NEED_VALUE("--failure");
            config.failure_id = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--format")) {
            CT_NEED_VALUE("--format");
            if (!ct_parse_format(argv[i],
                                 &config.report_format)) {
                CT_USAGE_FAIL(
                    "ctest: --format wants terminal, json, junit,"
                    " or markdown");
            }
            continue;
        }
        if (ct_cstr_equal(opt, "--jobs")) {
            uint64_t value = 0u;

            CT_NEED_VALUE("--jobs");
            if (!ct_parse_u64(argv[i], &value) || value == 0u ||
                value > 64u) {
                CT_USAGE_FAIL("ctest: --jobs wants 1..64");
            }
            config.jobs = (size_t)value;
            continue;
        }
        if (ct_cstr_equal(opt, "--serial")) {
            config.jobs = 1u;
            continue;
        }
        if (ct_cstr_equal(opt, "--timeout-ms")) {
            uint64_t value = 0u;

            CT_NEED_VALUE("--timeout-ms");
            if (!ct_parse_u64(argv[i], &value) || value == 0u) {
                CT_USAGE_FAIL("ctest: --timeout-ms wants a positive"
                              " number");
            }
            config.default_timeout_ms = value;
            continue;
        }
        if (ct_cstr_equal(opt, "--artifacts")) {
            CT_NEED_VALUE("--artifacts");
            config.artifacts_root = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--root")) {
            CT_NEED_VALUE("--root");
            config.repo_root = argv[i];
            continue;
        }
        if (ct_cstr_equal(opt, "--with") ||
            ct_cstr_equal(opt, "--without")) {
            bool enable = ct_cstr_equal(opt, "--with");
            CompilerKind kind;

            CT_NEED_VALUE("--with/--without");
            if (!ct_parse_compiler_word(argv[i], &kind)) {
                CT_USAGE_FAIL(
                    "ctest: --with/--without want candidate, gcc,"
                    " or clang");
            }
            config.compilers[kind] = enable;
            continue;
        }
        if (ct_cstr_equal(opt, "--opt")) {
            CT_NEED_VALUE("--opt");
            if (!optimization_level_parse(argv[i],
                                          ct_cstr_len(argv[i]),
                                          &config.only_opt)) {
                CT_USAGE_FAIL(
                    "ctest: --opt wants O0, O1, O2, O3, or OS");
            }
            continue;
        }
        CT_USAGE_FAIL("ctest: unknown option");
    }

#undef CT_NEED_VALUE
#undef CT_USAGE_FAIL

    if (want_help) {
        *usage_out = ct_strdup(arena, ct_usage);
        *config_out = config;
        return 0;
    }
    if (config.command == CT_COMMAND_NONE) {
        *usage_out = ct_strdup(arena, ct_usage);
        return 2;
    }
    if ((config.command == CT_COMMAND_REPLAY ||
         config.command == CT_COMMAND_REDUCE) &&
        config.failure_id == NULL) {
        *usage_out = ct_strdup(
            arena, "ctest: replay and reduce need --failure ID");
        return 2;
    }
    *config_out = config;
    return 0;
}
