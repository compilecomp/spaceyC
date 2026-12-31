/*
 * tests/unit/adapter_test.c — compiler adapter self tests
 * (architecture sections 5 and 19.9; wave 4, task W4-R).
 *
 * Style follows tests/scstd/arena_test.c: static case functions,
 * SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, one exported table at the
 * end (sc_adapter_test_table + count). The integrator links the table
 * into the test binary's main.
 *
 * Environment policy: gcc is guaranteed present (the toolchain that
 * builds these tests), so the gcc adapter is REALLY SPAWNED — both
 * the --version probe and two compiles. The candidate adapter is
 * exercised through the deterministic ct_candidate_create_at
 * override (adapter_internal.h) so no test mutates the process
 * environment. Availability of build/spaceyc depends on the build
 * state, so candidate assertions that need a live binary are
 * conditional on info.available; the bogus-path case is
 * unconditional.
 *
 * No heap, no stdio: each test owns a small SC_Arena for scratch.
 */

#include "test_harness.h"

#include "scstd/arena.h"

#include "testing/compiler/adapter_internal.h"
#include "testing/include/compiler.h"
#include "testing/include/platform.h"

#include <stddef.h>
#include <stdint.h>

/* Rendered-argv buffer for compiler_describe_argv (bounded, stack). */
#define ADAPTER_RENDER_CAPACITY 4096u

/* ------------------------------------------------------------------ */
/* Rendered argv helpers (newline separated, NUL terminated)           */
/* ------------------------------------------------------------------ */

static size_t adapter_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool adapter_bytes_equal(const char *a, size_t alen,
                                const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0u; i < alen; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

/* Line index of the first line exactly equal to needle; -1 when the
 * line never occurs (line-exact match: "-O2" must not be found inside
 * a longer flag). */
static int64_t adapter_line_index(const char *rendered,
                                  const char *needle)
{
    const size_t needle_len = adapter_cstr_len(needle);
    size_t begin = 0u;
    size_t index = 0u;

    for (;;) {
        size_t end = begin;

        while (rendered[end] != '\0' && rendered[end] != '\n') {
            ++end;
        }
        if (adapter_bytes_equal(rendered + begin, end - begin, needle,
                                needle_len)) {
            return (int64_t)index;
        }
        if (rendered[end] == '\0') {
            return -1;
        }
        begin = end + 1u;
        ++index;
    }
}

static bool adapter_has_line(const char *rendered, const char *needle)
{
    return adapter_line_index(rendered, needle) >= 0;
}

/* Both lines present, in the given order. */
static bool adapter_lines_in_order(const char *rendered,
                                   const char *first,
                                   const char *second)
{
    int64_t a = adapter_line_index(rendered, first);
    int64_t b = adapter_line_index(rendered, second);

    return a >= 0 && b >= 0 && a < b;
}

/* Number of rendered lines (== argc). */
static size_t adapter_line_count(const char *rendered)
{
    size_t count = 0u;
    size_t i = 0u;

    if (rendered[0] == '\0') {
        return 0u;
    }
    ++count;
    while (rendered[i] != '\0') {
        if (rendered[i] == '\n') {
            ++count;
        }
        ++i;
    }
    /* A trailing '\n' (after the last argv line) opens no empty line:
     * the renderer writes one '\n' per argument plus a terminator. */
    if (rendered[i - 1u] == '\n') {
        --count;
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* Shared fixtures                                                     */
/* ------------------------------------------------------------------ */

static bool adapter_write_fixture(const char *path, const char *text)
{
    return platform_write_file(path, text, adapter_cstr_len(text));
}

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

/*
 * Candidate preprocess_only describe: argv ends with exactly
 * -E, -o, out, src in that order; the candidate NEVER receives
 * -std/-O/-Werror (flags.h policy verified against src/compiler.c).
 */
static void describe_candidate_preprocess_only(void)
{
    SC_Arena arena;
    Compiler *candidate;
    CompileRequest request;
    char rendered[ADAPTER_RENDER_CAPACITY];
    size_t needed;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    candidate = ct_candidate_create_at("build/spaceyc");
    SC_TEST_ASSERT(candidate != NULL);

    request.source_path = "in.c";
    request.output_path = "out.i";
    request.standard_mode = "c23";     /* deliberately requested... */
    request.optimization = OPT_O2;     /* ...and deliberately ignored */
    request.warnings_as_errors = true; /* by the candidate adapter */
    request.preprocess_only = true;
    request.extra_args = NULL;
    request.extra_count = 0u;

    needed = compiler_describe_argv(candidate, &request, rendered,
                                    sizeof(rendered));
    SC_TEST_ASSERT(needed <= sizeof(rendered));

    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-E", "-o"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-o", "out.i"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "out.i", "in.c"));
    SC_TEST_ASSERT_EQ_U64(adapter_line_count(rendered), 5u);
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-std=c23"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-O2"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-Werror"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-fsyntax-only"));

    compiler_destroy(candidate);
    sc_arena_destroy(&arena);
}

/*
 * Candidate syntax mode: output_path is ignored by contract (object
 * emission is an M6+ milestone); the adapter must not invent -c/-o.
 */
static void describe_candidate_syntax_ignores_output(void)
{
    SC_Arena arena;
    Compiler *candidate;
    CompileRequest request;
    char rendered[ADAPTER_RENDER_CAPACITY];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    candidate = ct_candidate_create_at("build/spaceyc");
    SC_TEST_ASSERT(candidate != NULL);

    request.source_path = "in.c";
    request.output_path = "ignored.o";
    request.standard_mode = NULL;
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = false;
    request.extra_args = NULL;
    request.extra_count = 0u;

    SC_TEST_ASSERT(compiler_describe_argv(candidate, &request, rendered,
                                          sizeof(rendered)) <=
                   sizeof(rendered));
    SC_TEST_ASSERT(adapter_has_line(rendered, "-fsyntax-only"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-c"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-o"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "ignored.o"));

    compiler_destroy(candidate);
    sc_arena_destroy(&arena);
}

/*
 * Candidate extras pass through verbatim, in request order, before
 * the mode tail (-I <dir> / -D NAME[=VAL] / -U NAME are the accepted
 * candidate flags; src/compiler.c sc_parse_arguments).
 */
static void describe_candidate_extras_passthrough(void)
{
    SC_Arena arena;
    Compiler *candidate;
    const char *extra_storage[4];
    CompileRequest request;
    char rendered[ADAPTER_RENDER_CAPACITY];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    candidate = ct_candidate_create_at("build/spaceyc");
    SC_TEST_ASSERT(candidate != NULL);

    extra_storage[0] = "-DNAME=1";
    extra_storage[1] = "-I";
    extra_storage[2] = "incdir";
    extra_storage[3] = "-UNAME";

    request.source_path = "in.c";
    request.output_path = NULL;
    request.standard_mode = NULL;
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = false;
    request.extra_args = extra_storage;
    request.extra_count = 4u;

    SC_TEST_ASSERT(compiler_describe_argv(candidate, &request, rendered,
                                          sizeof(rendered)) <=
                   sizeof(rendered));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-DNAME=1", "-I"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-I", "incdir"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "incdir", "-UNAME"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-UNAME",
                                          "-fsyntax-only"));

    compiler_destroy(candidate);
    sc_arena_destroy(&arena);
}

/*
 * gcc compile describe: -std=c23, -O2, -fno-diagnostics-color, then
 * -c -o <out>, with the source last; -Werror only when requested.
 * argv[0] is the resolved executable spelling from CompilerInfo.
 */
static void describe_gcc_compile_object(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompilerInfo info;
    CompileRequest request;
    char rendered[ADAPTER_RENDER_CAPACITY];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);
    info = compiler_get_info(gcc);
    SC_TEST_ASSERT(info.executable_path != NULL);

    request.source_path = "in.c";
    request.output_path = "obj.o";
    request.standard_mode = "c23";
    request.optimization = OPT_O2;
    request.warnings_as_errors = false;
    request.preprocess_only = false;
    request.extra_args = NULL;
    request.extra_count = 0u;

    SC_TEST_ASSERT(compiler_describe_argv(gcc, &request, rendered,
                                          sizeof(rendered)) <=
                   sizeof(rendered));

    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-std=c23", "-O2"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-O2",
                                          "-fno-diagnostics-color"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered,
                                          "-fno-diagnostics-color",
                                          "-c"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-c", "-o"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-o", "obj.o"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "obj.o", "in.c"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-Werror"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-fsyntax-only"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-E"));

    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * gcc syntax-only describe: no output path -> -fsyntax-only ALONE
 * (gcc/clang reject -fsyntax-only combined with -o), -Werror only on
 * request, and preprocess_only maps to -E plus -o.
 */
static void describe_gcc_syntax_werror_and_preprocess(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompileRequest request;
    char rendered[ADAPTER_RENDER_CAPACITY];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);

    request.source_path = "in.c";
    request.output_path = NULL;
    request.standard_mode = "c23";
    request.optimization = OPT_O1;
    request.warnings_as_errors = true;
    request.preprocess_only = false;
    request.extra_args = NULL;
    request.extra_count = 0u;

    SC_TEST_ASSERT(compiler_describe_argv(gcc, &request, rendered,
                                          sizeof(rendered)) <=
                   sizeof(rendered));
    SC_TEST_ASSERT(adapter_has_line(rendered, "-fsyntax-only"));
    SC_TEST_ASSERT(adapter_has_line(rendered, "-Werror"));
    SC_TEST_ASSERT(adapter_has_line(rendered, "-O1"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-c"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-o"));

    request.output_path = "out.i";
    request.preprocess_only = true;
    request.warnings_as_errors = false;
    SC_TEST_ASSERT(compiler_describe_argv(gcc, &request, rendered,
                                          sizeof(rendered)) <=
                   sizeof(rendered));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-E", "-o"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "-o", "out.i"));
    SC_TEST_ASSERT(adapter_lines_in_order(rendered, "out.i", "in.c"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-c"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-fsyntax-only"));
    SC_TEST_ASSERT(!adapter_has_line(rendered, "-Werror"));

    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * Adapter resolution: gcc is REALLY SPAWNED (bounded --version probe)
 * and must come back available with a nonempty version string.
 */
static void gcc_adapter_available_with_version(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompilerInfo info;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);
    info = compiler_get_info(gcc);

    SC_TEST_ASSERT(info.available);
    SC_TEST_ASSERT(info.version_string != NULL);
    SC_TEST_ASSERT(info.version_string[0] != '\0');
    SC_TEST_ASSERT_EQ_U64((uint64_t)info.kind,
                          (uint64_t)COMPILER_GCC);
    SC_TEST_ASSERT(info.name != NULL);
    SC_TEST_ASSERT(info.executable_path != NULL);
    SC_TEST_ASSERT(info.executable_path[0] != '\0');
    /* available == true requires no reason (compiler.h). */
    SC_TEST_ASSERT(info.unavailable_reason == NULL ||
                   info.unavailable_reason[0] == '\0');

    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * A bogus executable spelling (deterministic override, no environment
 * mutation) yields available = false with a nonempty reason: jobs are
 * SKIPped with that reason, never silently (architecture 19.4).
 */
static void bogus_candidate_path_unavailable_with_reason(void)
{
    SC_Arena arena;
    Compiler *candidate;
    CompilerInfo info;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    candidate = ct_candidate_create_at("no/such/dir/spaceyc-bogus");
    SC_TEST_ASSERT(candidate != NULL);
    info = compiler_get_info(candidate);

    SC_TEST_ASSERT(!info.available);
    SC_TEST_ASSERT(info.unavailable_reason != NULL);
    SC_TEST_ASSERT(info.unavailable_reason[0] != '\0');
    /* The resolved spelling is still recorded verbatim. */
    SC_TEST_ASSERT(adapter_bytes_equal(
        info.executable_path, adapter_cstr_len(info.executable_path),
        "no/such/dir/spaceyc-bogus", 25u));

    compiler_destroy(candidate);
    sc_arena_destroy(&arena);
}

/*
 * Availability invariant on the clang adapter (host independent):
 * either available with a nonempty version, or unavailable with a
 * nonempty reason. This sandbox has no clang (verified), so the
 * reason branch is the one exercised here.
 */
static void clang_adapter_available_or_reasoned(void)
{
    SC_Arena arena;
    Compiler *clang;
    CompilerInfo info;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    clang = compiler_clang_create();
    SC_TEST_ASSERT(clang != NULL);
    info = compiler_get_info(clang);

    SC_TEST_ASSERT_EQ_U64((uint64_t)info.kind, (uint64_t)COMPILER_CLANG);
    if (info.available) {
        SC_TEST_ASSERT(info.version_string != NULL);
        SC_TEST_ASSERT(info.version_string[0] != '\0');
    } else {
        SC_TEST_ASSERT(info.unavailable_reason != NULL);
        SC_TEST_ASSERT(info.unavailable_reason[0] != '\0');
    }

    compiler_destroy(clang);
    sc_arena_destroy(&arena);
}

/*
 * Real gcc compile through the full adapter path (argv build, spawn,
 * bounded capture, per-call arena ownership): a valid file compiles
 * clean, and compiler_result_destroy releases both owned buffers and
 * zeroes the record (idempotent).
 */
static void gcc_real_compile_and_result_destroy(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompileRequest request;
    CompileResult result;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive("artifacts/selftest-adapter"));
    SC_TEST_ASSERT(adapter_write_fixture(
        "artifacts/selftest-adapter/ok.c",
        "int ok_function(void) { return 0; }\n"));

    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);

    request.source_path = "artifacts/selftest-adapter/ok.c";
    request.output_path = NULL;
    request.standard_mode = "c23";
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = false;
    request.extra_args = NULL;
    request.extra_count = 0u;

    result = compiler_compile(gcc, &request);
    SC_TEST_ASSERT(result.success);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.exit_code, 0u);
    SC_TEST_ASSERT(!result.timed_out);
    SC_TEST_ASSERT(!result.crashed);
    SC_TEST_ASSERT(!result.output_truncated);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.stderr_size, 0u);
    SC_TEST_ASSERT(result.duration_ms < 60000u);

    compiler_result_destroy(&result);
    SC_TEST_ASSERT(result.stdout_data == NULL);
    SC_TEST_ASSERT(result.stderr_data == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.stdout_size, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.stderr_size, 0u);
    compiler_result_destroy(&result); /* idempotent */

    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * Real gcc compile of an invalid file: an unsuccessful compilation is
 * a normal CompileResult (never a harness termination), with the
 * diagnostic captured on stderr.
 */
static void gcc_real_compile_failure_captures_stderr(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompileRequest request;
    CompileResult result;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive("artifacts/selftest-adapter"));
    SC_TEST_ASSERT(adapter_write_fixture(
        "artifacts/selftest-adapter/bad.c",
        "int int int;\n"));

    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);

    request.source_path = "artifacts/selftest-adapter/bad.c";
    request.output_path = NULL;
    request.standard_mode = "c23";
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = false;
    request.extra_args = NULL;
    request.extra_count = 0u;

    result = compiler_compile(gcc, &request);
    SC_TEST_ASSERT(!result.success);
    SC_TEST_ASSERT(result.exit_code != 0);
    SC_TEST_ASSERT(!result.timed_out);
    SC_TEST_ASSERT(!result.crashed);
    SC_TEST_ASSERT(result.stderr_size > 0u);
    SC_TEST_ASSERT(result.stderr_data != NULL);

    compiler_result_destroy(&result);
    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * Real gcc preprocess_only with an output path: the object-style -o
 * tail applies to -E as well, the preprocessed file lands on disk,
 * and stdout stays empty (it went to the file).
 */
static void gcc_real_preprocess_writes_output(void)
{
    SC_Arena arena;
    Compiler *gcc;
    CompileRequest request;
    CompileResult result;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive("artifacts/selftest-adapter"));
    SC_TEST_ASSERT(adapter_write_fixture(
        "artifacts/selftest-adapter/pp.c",
        "#define VALUE 42\nint table = VALUE;\n"));

    gcc = compiler_gcc_create();
    SC_TEST_ASSERT(gcc != NULL);

    request.source_path = "artifacts/selftest-adapter/pp.c";
    request.output_path = "artifacts/selftest-adapter/pp.i";
    request.standard_mode = "c23";
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = true;
    request.extra_args = NULL;
    request.extra_count = 0u;

    result = compiler_compile(gcc, &request);
    SC_TEST_ASSERT(result.success);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.exit_code, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)result.stdout_size, 0u);
    SC_TEST_ASSERT(platform_path_exists("artifacts/selftest-adapter/pp.i"));

    compiler_result_destroy(&result);
    compiler_destroy(gcc);
    sc_arena_destroy(&arena);
}

/*
 * Real candidate compile when build/spaceyc exists (the wave-2 binary
 * accepts -E with -o and -fsyntax-only). Build-state conditional so a
 * fresh checkout without build/ stays green: unavailable -> the
 * adapter reports a reason instead.
 */
static void candidate_real_preprocess_when_available(void)
{
    SC_Arena arena;
    Compiler *candidate;
    CompilerInfo info;
    CompileRequest request;
    CompileResult result;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(platform_mkdir_recursive("artifacts/selftest-adapter"));
    SC_TEST_ASSERT(adapter_write_fixture(
        "artifacts/selftest-adapter/cand.c",
        "int cand_value ;\n"));

    candidate = ct_candidate_create_at("build/spaceyc");
    SC_TEST_ASSERT(candidate != NULL);
    info = compiler_get_info(candidate);

    if (info.available) {
        SC_TEST_ASSERT(info.version_string != NULL);
        SC_TEST_ASSERT(info.version_string[0] != '\0');

        request.source_path = "artifacts/selftest-adapter/cand.c";
        request.output_path = "artifacts/selftest-adapter/cand.i";
        request.standard_mode = NULL;
        request.optimization = OPT_O0;
        request.warnings_as_errors = false;
        request.preprocess_only = true;
        request.extra_args = NULL;
        request.extra_count = 0u;

        result = compiler_compile(candidate, &request);
        SC_TEST_ASSERT(result.success);
        SC_TEST_ASSERT_EQ_U64((uint64_t)result.exit_code, 0u);
        SC_TEST_ASSERT(platform_path_exists(
            "artifacts/selftest-adapter/cand.i"));
        compiler_result_destroy(&result);
    } else {
        SC_TEST_ASSERT(info.unavailable_reason != NULL);
        SC_TEST_ASSERT(info.unavailable_reason[0] != '\0');
    }

    compiler_destroy(candidate);
    sc_arena_destroy(&arena);
}

const SC_Test sc_adapter_test_table[] = {
    { "adapter/describe_candidate_preprocess_only",
      describe_candidate_preprocess_only },
    { "adapter/describe_candidate_syntax_ignores_output",
      describe_candidate_syntax_ignores_output },
    { "adapter/describe_candidate_extras_passthrough",
      describe_candidate_extras_passthrough },
    { "adapter/describe_gcc_compile_object",
      describe_gcc_compile_object },
    { "adapter/describe_gcc_syntax_werror_and_preprocess",
      describe_gcc_syntax_werror_and_preprocess },
    { "adapter/gcc_adapter_available_with_version",
      gcc_adapter_available_with_version },
    { "adapter/bogus_candidate_path_unavailable_with_reason",
      bogus_candidate_path_unavailable_with_reason },
    { "adapter/clang_adapter_available_or_reasoned",
      clang_adapter_available_or_reasoned },
    { "adapter/gcc_real_compile_and_result_destroy",
      gcc_real_compile_and_result_destroy },
    { "adapter/gcc_real_compile_failure_captures_stderr",
      gcc_real_compile_failure_captures_stderr },
    { "adapter/gcc_real_preprocess_writes_output",
      gcc_real_preprocess_writes_output },
    { "adapter/candidate_real_preprocess_when_available",
      candidate_real_preprocess_when_available },
};

const size_t sc_adapter_test_table_count =
    sizeof(sc_adapter_test_table) / sizeof(sc_adapter_test_table[0]);
