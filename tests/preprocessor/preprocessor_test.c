#include "preprocessor.h"
#include "macro.h"
#include "interner.h"
#include "lexer.h"
#include "source.h"
#include "scstd/base.h"
#include "scstd/diagnostic.h"
#include "scstd/file.h"
#include "scstd/string.h"
#include "test_harness.h"
#include "token.h"

#include <stddef.h>
/*
 * Streaming preprocessor integration tests (src/preprocessor.h
 * contract; design sections 2.2, 3.2, 11.2; C23 6.10).
 *
 * Every test drives the preprocessor exactly the way compiler.c wires
 * the wave 2 pipeline: create the singleton source manager, register
 * and map the main file, build SC_PreprocessorInput, drain
 * sc_pp_next one token at a time, then destroy the preprocessor
 * before the source manager.
 *
 * Pieces:
 *   - counting_sink: diagnostic sink that counts errors and captures
 *     the last error message (pointer + length per the contract, plus
 *     a bounded copy so substring assertions never depend on the
 *     emitter's buffer lifetime).
 *   - create_test_file/delete_test_file: the file_test.c temp file
 *     pattern (sc_file_open create/truncate + write + close, unlink
 *     after), with every path recorded so a failed test can never
 *     leak files into the next one.
 *   - run_pp: per test driver. It creates the main file, registers
 *     and maps it, creates the preprocessor, applies include paths
 *     and CLI defines/undefs (all before the first sc_pp_next, per
 *     the contract), drains into a fixed token array with spellings
 *     copied through sc_pp_spelling, pulls EOF three more times
 *     (EOF must repeat), records counters, and destroys everything.
 *   - hook: optional mid stream assertion callback. It runs after
 *     every sc_pp_next pull (token != NULL) and once per emitted
 *     error diagnostic with token == NULL (the only window in which
 *     a caller can observe sc_pp_in_skipped_group from inside a pp
 *     call).
 *
 * Fixed documented caps: 128 drained tokens, 64 spelling bytes per
 * token, 16 registered files, 96 path bytes, 4 include paths,
 * 4 CLI defines, 4 CLI undefs, 160 captured message bytes. The
 * wave 3 tests add file scope long input buffers (16 KiB) and
 * drive sc_pp_next/sc_pp_spelling directly: the 64 byte spelling
 * copy of the shared drain cannot represent a view beyond 4096
 * bytes, and a despliced view is valid only until the next
 * sc_pp_spelling call, so those views are compared in place.
 *
 * Main and header files live under build/pp_test_*.c and
 * build/pp_test_*.h, created and removed by each test. The test
 * binary is staged in build/ and runs from the repository root, so
 * build/ exists whenever the suite runs.
 *
 * No stdio, no malloc family, no VLA, no recursion. <string.h> is
 * never included: scstd/string.h shadows it under -Iscstd.
 */

/* ---- byte helpers (no <string.h>) -------------------------------------- */

static size_t pp_strlen(const char *s)
{
    size_t length = 0u;

    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String pp_str(const char *s)
{
    SC_String out;

    out.data = s;
    out.length = pp_strlen(s);
    return out;
}

static bool pp_bytes_equal(const char *a, size_t a_len,
                           const char *b, size_t b_len)
{
    size_t i;

    if (a_len != b_len) {
        return false;
    }
    for (i = 0u; i < a_len; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

/* Substring search over bounded bytes (needle is NUL terminated). */
static bool pp_contains(const char *hay, size_t hay_len,
                         const char *needle)
{
    size_t needle_len = pp_strlen(needle);
    size_t i;

    if (needle_len == 0u) {
        return true;
    }
    if (hay_len < needle_len) {
        return false;
    }
    for (i = 0u; i + needle_len <= hay_len; ++i) {
        size_t j;
        bool same = true;

        for (j = 0u; j < needle_len; ++j) {
            if (hay[i + j] != needle[j]) {
                same = false;
                break;
            }
        }
        if (same) {
            return true;
        }
    }
    return false;
}

/* Bounded copy; returns the copied length (never past cap). */
static size_t pp_copy_bounded(char *dst, size_t cap,
                              const char *src, size_t len)
{
    size_t n = len;
    size_t i;

    if (n > cap) {
        n = cap;
    }
    for (i = 0u; i < n; ++i) {
        dst[i] = src[i];
    }
    return n;
}

/* ---- diagnostic sink and captured state --------------------------------- */

static uint32_t test_diag_errors;
static const char *test_last_error_ptr; /* borrowed view, per contract */
static size_t test_last_error_ptr_len;
static char test_last_error[160];       /* bounded copy for assertions */
static size_t test_last_error_len;

/*
 * Hook plumbing. The hook is invoked after every sc_pp_next pull
 * (token != NULL) and once per emitted error diagnostic from the
 * sink (token == NULL), while the preprocessor is still live.
 */
typedef void (*PP_HookFn)(SC_Preprocessor *pp, const SC_Token *token,
                          void *user);

static SC_Preprocessor *test_current_pp;
static PP_HookFn test_hook;
static void *test_hook_user;

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    (void)location;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        test_diag_errors++;
        test_last_error_ptr = message.data;
        test_last_error_ptr_len = message.length;
        test_last_error_len = pp_copy_bounded(
            test_last_error, sizeof(test_last_error),
            message.data != NULL ? message.data : "", message.length);
        if (test_hook != NULL && test_current_pp != NULL) {
            test_hook(test_current_pp, NULL, test_hook_user);
        }
    }
}

/* True when the last captured error message contains the text. */
static bool last_error_contains(const char *needle)
{
    return pp_contains(test_last_error, test_last_error_len, needle);
}

static void pp_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);

    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
    test_last_error_len = 0u;
    test_last_error_ptr = NULL;
    test_last_error_ptr_len = 0u;
}

/* ---- environment cleanup ------------------------------------------------- */

/*
 * Every created file path is recorded here so the suite can reset to
 * a clean state at the start of each test, even when a previous test
 * failed midway through its own cleanup. Paths are relative to the
 * repository root (the working directory of make test).
 */
#define PP_MAX_PATHS 16u
#define PP_PATH_MAX 96u

static char test_paths[PP_MAX_PATHS][PP_PATH_MAX];
static size_t test_path_count;

static void pp_env_reset(void)
{
    size_t i;

    /* Force-destroy any live source manager singleton (failed earlier
     * tests must not leak file ids into this one). */
    (void)sc_source_destroy(sc_source_create());
    for (i = 0u; i < test_path_count; ++i) {
        (void)sc_file_unlink(pp_str(test_paths[i]));
    }
    test_path_count = 0u;
    test_current_pp = NULL;
    test_hook = NULL;
    test_hook_user = NULL;
    /* Reinstall this suite's sink: other suites re-init the sink. */
    (void)sc_diag_init(counting_sink, NULL);
}

/* ---- temp files (file_test.c pattern) ------------------------------------ */

static bool create_test_file(const char *path, const char *content)
{
    SC_File file;
    SC_Status status;
    size_t written = 0u;
    size_t len = pp_strlen(content);

    (void)sc_file_unlink(pp_str(path)); /* stale file from a failed run */
    status = sc_file_open(&file, pp_str(path), true, true, true, true);
    if (status != SC_OK) {
        sc_test_fail(__FILE__, __LINE__, "create_test_file: open failed");
        return false;
    }
    status = sc_file_write(&file, content, len, &written);
    if (status != SC_OK || written != len) {
        sc_file_close(&file);
        sc_test_fail(__FILE__, __LINE__, "create_test_file: write failed");
        return false;
    }
    sc_file_close(&file);

    if (test_path_count < PP_MAX_PATHS) {
        (void)pp_copy_bounded(test_paths[test_path_count], PP_PATH_MAX,
                              path, pp_strlen(path));
        test_path_count++;
    } else {
        sc_test_fail(__FILE__, __LINE__, "path registry full");
        return false;
    }
    return true;
}

static void delete_test_file(const char *path)
{
    (void)sc_file_unlink(pp_str(path));
}

/* ---- per test driver ------------------------------------------------------ */

#define PP_MAX_TOKENS 128u    /* drained output token cap */
#define PP_MAX_SPELLING 64u   /* copied spelling bytes per token */
#define PP_MAX_OPT_ITEMS 4u   /* include paths / defines / undefs */

typedef struct {
    const char *include_paths[PP_MAX_OPT_ITEMS];
    size_t include_path_count;
    const char *cli_defines[PP_MAX_OPT_ITEMS]; /* NAME or NAME=VALUE */
    size_t cli_define_count;
    const char *cli_undefs[PP_MAX_OPT_ITEMS];   /* NAME */
    size_t cli_undef_count;
    PP_HookFn hook;
    void *hook_user;
} PP_Options;

static void pp_opts_init(PP_Options *opts)
{
    size_t i;

    for (i = 0u; i < PP_MAX_OPT_ITEMS; ++i) {
        opts->include_paths[i] = NULL;
        opts->cli_defines[i] = NULL;
        opts->cli_undefs[i] = NULL;
    }
    opts->include_path_count = 0u;
    opts->cli_define_count = 0u;
    opts->cli_undef_count = 0u;
    opts->hook = NULL;
    opts->hook_user = NULL;
}

typedef struct {
    SC_Token tokens[PP_MAX_TOKENS];
    char spellings[PP_MAX_TOKENS][PP_MAX_SPELLING];
    size_t spelling_lengths[PP_MAX_TOKENS];
    size_t count;             /* non-EOF tokens collected */
    uint32_t main_file_id;
    uint32_t eof_extra_bad;    /* extra EOF pulls that returned non-EOF */
    uint32_t non_ok_status;   /* sc_pp_next calls that returned != SC_OK */
    uint32_t bad_spelling;     /* sc_pp_spelling failures */
    uint32_t pp_token_count;  /* sc_pp_token_count after the drain */
    uint32_t pp_error_count;  /* sc_pp_error_count after the drain */
    uint32_t error_delta;     /* sink errors emitted during the run */
} PP_Result;

/* One physical result workspace, reused by every run (ACS 34.2). */
static PP_Result g_result;

typedef struct {
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    const char *main_path;
    uint32_t file_id;
    uint32_t errors_before;
    uint32_t error_delta;
    bool live;
} PP_Run;

static void pp_run_init(PP_Run *run, const char *path)
{
    run->mgr = NULL;
    run->pp = NULL;
    run->main_path = path;
    run->file_id = 0u;
    run->errors_before = test_diag_errors;
    run->error_delta = 0u;
    run->live = false;
    run->mapping.data = NULL;
    run->mapping.length = 0u;
}

/* Splits NAME or NAME=VALUE; bare NAME defines to "1" (the -D NAME
 * CLI convention documented in preprocessor.h). */
static bool pp_apply_cli_define(SC_Preprocessor *pp, const char *spec)
{
    size_t len = pp_strlen(spec);
    size_t eq = 0u;
    bool has_eq = false;
    SC_String name;
    SC_String value;

    for (eq = 0u; eq < len; ++eq) {
        if (spec[eq] == '=') {
            has_eq = true;
            break;
        }
    }
    name.data = spec;
    name.length = eq;
    if (!has_eq) {
        value.data = "1";
        value.length = 1u;
    } else if (eq + 1u == len) {
        value.data = ""; /* NAME= : empty replacement is allowed */
        value.length = 0u;
    } else {
        value.data = spec + eq + 1u;
        value.length = len - eq - 1u;
    }
    return sc_pp_define_cli(pp, name, value) == SC_OK;
}

static void pp_end(PP_Run *run);

static bool pp_begin(PP_Run *run, const char *path, const char *content,
                     const PP_Options *opts)
{
    pp_run_init(run, path);

    if (!create_test_file(path, content)) {
        return false;
    }
    run->mgr = sc_source_create();
    if (run->mgr == NULL) {
        sc_test_fail(__FILE__, __LINE__, "source manager create failed");
        delete_test_file(path);
        return false;
    }
    if (sc_source_register(run->mgr, pp_str(path), &run->file_id) != SC_OK) {
        sc_test_fail(__FILE__, __LINE__, "source register failed");
        sc_source_destroy(run->mgr);
        run->mgr = NULL;
        delete_test_file(path);
        return false;
    }
    if (sc_source_map(run->mgr, run->file_id, &run->mapping) != SC_OK) {
        sc_test_fail(__FILE__, __LINE__, "source map failed");
        sc_source_destroy(run->mgr);
        run->mgr = NULL;
        delete_test_file(path);
        return false;
    }
    run->input.file_id = run->file_id;
    run->input.path = pp_str(path);
    run->input.input = &run->mapping;
    run->pp = sc_pp_create(&run->input);
    if (run->pp == NULL) {
        sc_test_fail(__FILE__, __LINE__, "sc_pp_create failed");
        sc_source_destroy(run->mgr);
        run->mgr = NULL;
        delete_test_file(path);
        return false;
    }
    test_current_pp = run->pp;
    test_hook = opts != NULL ? opts->hook : NULL;
    test_hook_user = opts != NULL ? opts->hook_user : NULL;
    run->live = true;

    /* Options are applied before the first sc_pp_next call. */
    if (opts != NULL) {
        size_t i;

        for (i = 0u; i < opts->include_path_count; ++i) {
            if (sc_pp_add_include_path(run->pp,
                                       pp_str(opts->include_paths[i])) !=
                SC_OK) {
                sc_test_fail(__FILE__, __LINE__,
                             "sc_pp_add_include_path failed");
                pp_end(run);
                return false;
            }
        }
        for (i = 0u; i < opts->cli_define_count; ++i) {
            if (!pp_apply_cli_define(run->pp, opts->cli_defines[i])) {
                sc_test_fail(__FILE__, __LINE__,
                             "sc_pp_define_cli failed");
                pp_end(run);
                return false;
            }
        }
        for (i = 0u; i < opts->cli_undef_count; ++i) {
            /* Silent by contract: the status of undefining a name
             * that is not defined carries no diagnostic requirement,
             * so only real failures (invalid arguments) are caught
             * here by the error delta checks in the tests. */
            (void)sc_pp_undef_cli(run->pp, pp_str(opts->cli_undefs[i]));
        }
    }
    return true;
}

static void pp_end(PP_Run *run)
{
    if (!run->live) {
        return;
    }
    test_current_pp = NULL;
    test_hook = NULL;
    test_hook_user = NULL;
    sc_pp_destroy(run->pp);
    run->pp = NULL;
    sc_source_destroy(run->mgr);
    run->mgr = NULL;
    delete_test_file(run->main_path);
    run->error_delta = test_diag_errors - run->errors_before;
    run->live = false;
}

/* Drains the stream to the first EOF, then pulls EOF three more
 * times (the contract requires EOF to repeat). Spellings of every
 * non-error token are copied through sc_pp_spelling. */
static bool pp_drain(PP_Run *run)
{
    SC_Token tok;
    size_t i;

    for (;;) {
        SC_Status status = sc_pp_next(run->pp, &tok);

        if (status != SC_OK) {
            g_result.non_ok_status++;
        }
        if (test_hook != NULL) {
            test_hook(run->pp, &tok, test_hook_user);
        }
        if (tok.kind == SC_TOKEN_EOF) {
            break;
        }
        if (g_result.count >= PP_MAX_TOKENS) {
            sc_test_fail(__FILE__, __LINE__, "pp drain exceeded token cap");
            return false;
        }
        g_result.tokens[g_result.count] = tok;
        g_result.spelling_lengths[g_result.count] = 0u;
        if (tok.kind != SC_TOKEN_ERROR) {
            SC_String view;

            if (sc_pp_spelling(run->pp, &tok, &view) == SC_OK &&
                view.data != NULL) {
                g_result.spelling_lengths[g_result.count] = pp_copy_bounded(
                    g_result.spellings[g_result.count], PP_MAX_SPELLING,
                    view.data, view.length);
            } else {
                g_result.bad_spelling++;
            }
        }
        g_result.count++;
    }
    for (i = 0u; i < 3u; ++i) {
        SC_Status status = sc_pp_next(run->pp, &tok);

        if (status != SC_OK) {
            g_result.non_ok_status++;
        }
        if (tok.kind != SC_TOKEN_EOF) {
            g_result.eof_extra_bad++;
        }
        if (test_hook != NULL) {
            test_hook(run->pp, &tok, test_hook_user);
        }
    }
    g_result.pp_token_count = sc_pp_token_count(run->pp);
    g_result.pp_error_count = sc_pp_error_count(run->pp);
    return true;
}

/*
 * Convenience driver: create the main file, run the stream to EOF,
 * destroy everything, and leave the drained result plus the error
 * delta in g_result.
 */
static bool run_pp(const char *path, const char *content,
                   const PP_Options *opts)
{
    PP_Run run;
    bool ok;

    g_result.count = 0u;
    g_result.eof_extra_bad = 0u;
    g_result.non_ok_status = 0u;
    g_result.bad_spelling = 0u;
    g_result.main_file_id = 0u;
    g_result.pp_token_count = 0u;
    g_result.pp_error_count = 0u;
    g_result.error_delta = 0u;

    if (!pp_begin(&run, path, content, opts)) {
        return false;
    }
    g_result.main_file_id = run.file_id;
    ok = pp_drain(&run);
    pp_end(&run);
    g_result.error_delta = run.error_delta;
    return ok;
}

/* ---- result helpers ------------------------------------------------------- */

static bool result_spell_is(size_t index, const char *text)
{
    return pp_bytes_equal(g_result.spellings[index],
                          g_result.spelling_lengths[index],
                          text, pp_strlen(text));
}

static size_t result_count_spell(const char *text)
{
    size_t n = 0u;
    size_t i;

    for (i = 0u; i < g_result.count; ++i) {
        if (g_result.tokens[i].kind != SC_TOKEN_ERROR &&
            result_spell_is(i, text)) {
            ++n;
        }
    }
    return n;
}

static bool result_kind_is(size_t index, uint16_t kind)
{
    return g_result.tokens[index].kind == kind;
}

static bool result_bol(size_t index)
{
    return (g_result.tokens[index].flags & SC_TOKEN_FLAG_BOL) != 0u;
}

/* ---- shared hooks ---------------------------------------------------------- */

/*
 * Locate hook: on the first EOF pull (the preprocessor is still
 * live), resolves tokens[0] and tokens[1] through sc_pp_locate so
 * #line tests observe the reported line numbers.
 */
static bool locate_done;
static SC_Status locate_status[2];
static uint32_t locate_line[2];
static uint32_t locate_column[2];

static void locate_hook(SC_Preprocessor *pp, const SC_Token *token,
                        void *user)
{
    (void)user;
    if (token == NULL || token->kind != SC_TOKEN_EOF || locate_done) {
        return;
    }
    locate_done = true;
    if (g_result.count > 0u) {
        locate_status[0] = sc_pp_locate(
            pp, g_result.tokens[0].file_id, g_result.tokens[0].offset,
            &locate_line[0], &locate_column[0]);
    }
    if (g_result.count > 1u) {
        locate_status[1] = sc_pp_locate(
            pp, g_result.tokens[1].file_id, g_result.tokens[1].offset,
            &locate_line[1], &locate_column[1]);
    }
}

static void locate_reset(void)
{
    locate_done = false;
    locate_status[0] = SC_INVALID_ARGUMENT;
    locate_status[1] = SC_INVALID_ARGUMENT;
    locate_line[0] = 0u;
    locate_line[1] = 0u;
    locate_column[0] = 0u;
    locate_column[1] = 0u;
}

/*
 * Skipped group hook: records whether the preprocessor ever reports
 * being inside a skipped conditional group, from either the
 * diagnostic sink (token == NULL) or a drain pull.
 */
static bool saw_in_skipped;

static void skip_flag_hook(SC_Preprocessor *pp, const SC_Token *token,
                           void *user)
{
    (void)token;
    (void)user;
    if (pp != NULL && sc_pp_in_skipped_group(pp)) {
        saw_in_skipped = true;
    }
}

/*
 * Mapping lifetime hook: at the first EOF pull (main file fully
 * consumed), re-resolves the first main file token's spelling; the
 * mapping must stay live until sc_pp_destroy.
 */
static bool lifetime_done;
static bool lifetime_ok;
static char lifetime_bytes[PP_MAX_SPELLING];
static size_t lifetime_len;

static void lifetime_hook(SC_Preprocessor *pp, const SC_Token *token,
                          void *user)
{
    SC_String view;

    (void)user;
    if (token == NULL || token->kind != SC_TOKEN_EOF || lifetime_done) {
        return;
    }
    lifetime_done = true;
    if (g_result.count > 0u &&
        sc_pp_spelling(pp, &g_result.tokens[0], &view) == SC_OK &&
        view.data != NULL) {
        lifetime_len = pp_copy_bounded(lifetime_bytes, PP_MAX_SPELLING,
                                       view.data, view.length);
        lifetime_ok = true;
    }
}

/* ---- pass through ---------------------------------------------------------- */

static void pass_through_plain_text(void)
{
    PP_Options opts;

    pp_env_reset();
    locate_reset();
    pp_opts_init(&opts);
    opts.hook = locate_hook;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "int main(void) { return 0; }\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.non_ok_status, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.bad_spelling, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 10u);
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, g_result.main_file_id);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_LPAREN));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_KW_VOID));
    SC_TEST_ASSERT(result_kind_is(4, SC_TOKEN_RPAREN));
    SC_TEST_ASSERT(result_kind_is(5, SC_TOKEN_LBRACE));
    SC_TEST_ASSERT(result_kind_is(6, SC_TOKEN_KW_RETURN));
    SC_TEST_ASSERT(result_kind_is(7, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(8, SC_TOKEN_SEMICOLON));
    SC_TEST_ASSERT(result_kind_is(9, SC_TOKEN_RBRACE));
    SC_TEST_ASSERT(result_spell_is(0, "int"));
    SC_TEST_ASSERT(result_spell_is(1, "main"));
    SC_TEST_ASSERT(result_spell_is(2, "("));
    SC_TEST_ASSERT(result_spell_is(3, "void"));
    SC_TEST_ASSERT(result_spell_is(4, ")"));
    SC_TEST_ASSERT(result_spell_is(5, "{"));
    SC_TEST_ASSERT(result_spell_is(6, "return"));
    SC_TEST_ASSERT(result_spell_is(7, "0"));
    SC_TEST_ASSERT(result_spell_is(8, ";"));
    SC_TEST_ASSERT(result_spell_is(9, "}"));
    /* The very first token begins the file's first logical line. */
    SC_TEST_ASSERT(result_bol(0));
    SC_TEST_ASSERT(!result_bol(1));
    /* Line lookup on an unmodified file reports physical line 1. */
    SC_TEST_ASSERT(locate_status[0] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[0], 1u);
    SC_TEST_ASSERT_EQ_U64(locate_column[0], 1u);
}

/* ---- object macros ---------------------------------------------------------- */

static void object_macro_repeats_expansion(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#define A 42\nA A\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "42"));
    SC_TEST_ASSERT(result_spell_is(1, "42"));
    /* Body tokens are macro owned. */
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[1].file_id, SC_MACRO_FILE_ID);
}

static void object_macro_multi_token_body(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#define M 1 + 2\nM\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PLUS));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));
    SC_TEST_ASSERT(result_spell_is(1, "+"));
    SC_TEST_ASSERT(result_spell_is(2, "2"));
}

static void object_macro_empty_body(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#define E\nE x\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void object_macro_in_context(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define N 5\nint arr N;\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_SEMICOLON));
    SC_TEST_ASSERT(result_spell_is(1, "arr"));
    SC_TEST_ASSERT(result_spell_is(2, "5"));
}

/* ---- function macros -------------------------------------------------------- */

static void function_macro_substitutes_args(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define ADD(a,b) a+b\nADD(1,2)\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PLUS));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));
    SC_TEST_ASSERT(result_spell_is(1, "+"));
    SC_TEST_ASSERT(result_spell_is(2, "2"));
    /* Every token of an expansion is macro owned (design 0.3 rule 4:
     * macro replacement tokens own the spelling data they need and
     * never reference a source mapping); argument tokens were
     * materialized into owned storage by the collector, exactly like
     * body tokens (macro.h output token fields). */
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[1].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[2].file_id, SC_MACRO_FILE_ID);
}

static void function_macro_stringize(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define S(x) #x\nS(hello)\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_STRING_CONST));
    SC_TEST_ASSERT(result_spell_is(0, "\"hello\""));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
}

static void function_macro_paste(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define G(a,b) a##b\nG(x,1)\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(0, "x1"));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
}

static void function_macro_wrong_arg_count_recovers(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define ADD(a,b) a+b\nADD(1)\nz\n", NULL));
    /* Wrong argument count is diagnosed and the stream resynchronizes:
     * the invocation produces no expanded result, later tokens still
     * arrive, and the drain still reaches a repeating EOF. */
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("z"), 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

/* ---- undef and redefinition -------------------------------------------------- */

static void undef_removes_macro(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 1\n#undef A\nA\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(0, "A"));
    /* Unexpanded: a plain source token from the main file. */
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, g_result.main_file_id);
}

static void undef_non_macro_silent(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#undef NOPE\nx\n",
                          NULL));
    /* C23 6.10.3.5: #undef of a non macro is a silent no-op. */
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void redefine_identical_allowed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 1\n#define A 1\nA\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));
}

static void redefine_different_error_keeps_original(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 1\n#define A 2\nA\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    /* macro.h: the original definition is kept. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));
}

/* ---- conditionals ------------------------------------------------------------- */

static void conditional_true_arm(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 1\nx\n#else\ny\n#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void conditional_false_arm_else(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\nx\n#else\ny\n#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "y"));
}

static void conditional_ifdef_ifndef_combos(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A\n"
                          "#ifdef A\nyes\n#else\nno\n#endif\n"
                          "#ifndef A\nbad\n#else\ngood\n#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "yes"));
    SC_TEST_ASSERT(result_spell_is(1, "good"));
}

static void conditional_nested_three_deep(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 1\n"
                          "#if 0\n"
                          "a\n"
                          "#else\n"
                          "#if 1\n"
                          "b\n"
                          "#else\n"
                          "c\n"
                          "#endif\n"
                          "#endif\n"
                          "#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "b"));
}

static void conditional_elif_middle_arm(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\na\n#elif 1\nb\n#else\nc\n#endif\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "b"));
}

static void conditional_elif_after_taken_arm_suppressed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 1\nx\n#elif 1/0\ny\n#endif\n", NULL));
    /* A #elif after a taken arm is never evaluated: the division by
     * zero must not be diagnosed. */
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void error_suppressed_in_skipped_group(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n#error oops\n#endif\nok\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void in_skipped_group_flag_observed(void)
{
    PP_Options opts;

    pp_env_reset();
    saw_in_skipped = false;
    pp_opts_init(&opts);
    opts.hook = skip_flag_hook;
    /* An unterminated skipped group: the #error is suppressed and the
     * missing #endif is diagnosed while the group is still open, so
     * the sink time hook can observe sc_pp_in_skipped_group. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n#error oops\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 1u);
    SC_TEST_ASSERT(!last_error_contains("oops"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
    SC_TEST_ASSERT(saw_in_skipped);
}

static void if_division_by_zero_live_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 1/0\n#endif\nok\n", NULL));
    /* Division by zero in an evaluated #if expression is an error. */
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("ok"), 1u);
}

/* ---- #if expressions ----------------------------------------------------------- */

static void if_object_macro_expression(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define N 2\n#if N+1 == 3\nok\n#endif\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void if_function_macro_expression(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define F(x) ((x)*2)\n#if F(3) == 6\nok\n#endif\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void if_defined_or_short_circuit(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if defined(A) || 1\nok\n#endif\n", NULL));
    /* A is undefined; the right operand still selects the arm. */
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void if_defined_both_forms(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 1\n#if defined A && defined(A)\nok\n#endif\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

/* ---- directives from expansion --------------------------------------------------- */

static void object_macro_hash_body_diagnosed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define D # define X 1\nD\n", NULL));
    /* macro.h: a # in an object like macro is diagnosed as an error;
     * the failed define leaves D undefined. */
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(0, "D"));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id,
                          g_result.main_file_id);
}

static void directive_from_expansion_not_executed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define P(x) x\nP(# define Q 1)\nQ\n", NULL));
    /* The expansion spells a directive, but a directive produced by
     * macro expansion never executes: the tokens pass through and Q
     * is not defined. */
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 5u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_HASH));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(4, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "define"));
    SC_TEST_ASSERT(result_spell_is(2, "Q"));
    SC_TEST_ASSERT(result_spell_is(3, "1"));
    SC_TEST_ASSERT(result_spell_is(4, "Q"));
}

/* ---- includes ---------------------------------------------------------------------- */

static void include_quoted_from_including_dir(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_inc1.h",
                                    "int from_header;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_inc1.h\"\nz\n", NULL));
    delete_test_file("build/pp_test_inc1.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_SEMICOLON));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "from_header"));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
    /* Included tokens carry the include's file id and resolve their
     * spellings through that mapping. */
    SC_TEST_ASSERT(g_result.tokens[0].file_id != g_result.main_file_id);
    SC_TEST_ASSERT(g_result.tokens[1].file_id != g_result.main_file_id);
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[3].file_id,
                          g_result.main_file_id);
}

static void include_angle_via_search_path(void)
{
    PP_Options opts;

    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_i.h",
                                    "int via_angle;\n"));
    pp_opts_init(&opts);
    opts.include_paths[0] = "build";
    opts.include_path_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include <pp_test_i.h>\nz\n", &opts));
    delete_test_file("build/pp_test_i.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_spell_is(1, "via_angle"));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
}

static void include_quoted_via_search_path(void)
{
    PP_Options opts;

    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_i.h",
                                    "int via_quoted;\n"));
    pp_opts_init(&opts);
    opts.include_paths[0] = "build";
    opts.include_path_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_i.h\"\nq\n", &opts));
    delete_test_file("build/pp_test_i.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_spell_is(1, "via_quoted"));
    SC_TEST_ASSERT(result_spell_is(3, "q"));
}

static void include_angle_ignores_including_dir(void)
{
    pp_env_reset();
    /* The header sits next to the main file and no -I path contains
     * it: the angle form must not find it. */
    SC_TEST_ASSERT(create_test_file("build/pp_test_local.h",
                                    "int leaked;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include <pp_test_local.h>\nok\n", NULL));
    delete_test_file("build/pp_test_local.h");
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("pp_test_local.h"));
    SC_TEST_ASSERT_EQ_U64(result_count_spell("leaked"), 0u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("ok"), 1u);
}

static void include_missing_names_file(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_absent.h\"\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("pp_test_absent.h"));
    SC_TEST_ASSERT_EQ_U64(result_count_spell("ok"), 1u);
}

static void include_guard_idiom(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_guard.h",
                                    "#ifndef PP_TEST_GUARD_H\n"
                                    "#define PP_TEST_GUARD_H\n"
                                    "int guarded;\n"
                                    "#endif\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_guard.h\"\n"
                          "#include \"pp_test_guard.h\"\n"
                          "z\n", NULL));
    delete_test_file("build/pp_test_guard.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_spell_is(1, "guarded"));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
    SC_TEST_ASSERT_EQ_U64(result_count_spell("guarded"), 1u);
}

static void pragma_once_header_included_twice(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_once.h",
                                    "#pragma once\n"
                                    "int onced;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_once.h\"\n"
                          "#include \"pp_test_once.h\"\n"
                          "z\n", NULL));
    delete_test_file("build/pp_test_once.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_spell_is(1, "onced"));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
    SC_TEST_ASSERT_EQ_U64(result_count_spell("onced"), 1u);
}

static void include_nested_order(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(create_test_file("build/pp_test_c.h", "int c_tok;\n"));
    SC_TEST_ASSERT(create_test_file("build/pp_test_b.h",
                                    "#include \"pp_test_c.h\"\n"
                                    "int b_tok;\n"));
    SC_TEST_ASSERT(create_test_file("build/pp_test_a.h",
                                    "#include \"pp_test_b.h\"\n"
                                    "int a_tok;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_a.h\"\nz\n", NULL));
    delete_test_file("build/pp_test_c.h");
    delete_test_file("build/pp_test_b.h");
    delete_test_file("build/pp_test_a.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 10u);
    /* C's tokens first, then B's, then A's, then main's. */
    SC_TEST_ASSERT(result_spell_is(1, "c_tok"));
    SC_TEST_ASSERT(result_spell_is(4, "b_tok"));
    SC_TEST_ASSERT(result_spell_is(7, "a_tok"));
    SC_TEST_ASSERT(result_spell_is(9, "z"));
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(6, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(9, SC_TOKEN_IDENTIFIER));
    /* Every included token comes from a file other than main. */
    SC_TEST_ASSERT(g_result.tokens[1].file_id != g_result.main_file_id);
    SC_TEST_ASSERT(g_result.tokens[4].file_id != g_result.main_file_id);
    SC_TEST_ASSERT(g_result.tokens[7].file_id != g_result.main_file_id);
}

static void include_in_skipped_group_not_opened(void)
{
    pp_env_reset();
    /* pp_test_ghost.h is never created: an include inside a skipped
     * group must never be opened, so no error can occur. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n"
                          "#include \"pp_test_ghost.h\"\n"
                          "#endif\n"
                          "ok\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void pragma_once_self_include_main(void)
{
    pp_env_reset();
    /* The main file carries #pragma once and a header includes the
     * main file path back: the re inclusion is skipped, so main's
     * tokens appear exactly once. */
    SC_TEST_ASSERT(create_test_file("build/pp_test_self.h",
                                    "#include \"pp_test_main.c\"\n"
                                    "int from_h;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#pragma once\n"
                          "int main_tok;\n"
                          "#include \"pp_test_self.h\"\n"
                          "int after;\n", NULL));
    delete_test_file("build/pp_test_self.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 9u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("main_tok"), 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("from_h"), 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("after"), 1u);
}

/* ---- command line defines --------------------------------------------------------- */

static void cli_define_bare_name_is_one(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_defines[0] = "PPCLI";
    opts.cli_define_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#ifdef PPCLI\nok\n#else\nbad\n#endif\n"
                          "PPCLI\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
    SC_TEST_ASSERT(result_spell_is(1, "1"));
}

static void cli_define_value_tokens(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_defines[0] = "PV=41+1";
    opts.cli_define_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "PV\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PLUS));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "41"));
    SC_TEST_ASSERT(result_spell_is(1, "+"));
    SC_TEST_ASSERT(result_spell_is(2, "1"));
}

static void cli_define_empty_value(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_defines[0] = "PE=";
    opts.cli_define_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#ifdef PE\nok\n#else\nbad\n#endif\n"
                          "PE x\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
    /* PE is defined but expands to nothing: only x follows. */
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "x"));
}

static void cli_undef_after_define(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_defines[0] = "PU";
    opts.cli_define_count = 1u;
    opts.cli_undefs[0] = "PU";
    opts.cli_undef_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#ifdef PU\nbad\n#else\ngood\n#endif\n"
                          "PU\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "good"));
    /* The name is a plain identifier again: a source token. */
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "PU"));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[1].file_id,
                          g_result.main_file_id);
}

static void cli_undef_never_defined_silent(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_undefs[0] = "PNEVER";
    opts.cli_undef_count = 1u;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#ifdef PNEVER\nbad\n#else\ngood\n#endif\n",
                          &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "good"));
}

/* ---- #error and #line -------------------------------------------------------------- */

static void error_directive_message_text(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#error this is wrong\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("this is wrong"));
    /* The #error is consumed after being emitted: ok still arrives. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void line_directive_sets_line(void)
{
    PP_Options opts;

    pp_env_reset();
    locate_reset();
    pp_opts_init(&opts);
    opts.hook = locate_hook;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#line 100\nx\n",
                          &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(locate_status[0] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[0], 100u);
    SC_TEST_ASSERT_EQ_U64(locate_column[0], 1u);
}

static void line_directive_chains(void)
{
    PP_Options opts;

    pp_env_reset();
    locate_reset();
    pp_opts_init(&opts);
    opts.hook = locate_hook;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#line 100\nx\n#line 500\ny\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
    SC_TEST_ASSERT(result_spell_is(1, "y"));
    SC_TEST_ASSERT(locate_status[0] == SC_OK);
    SC_TEST_ASSERT(locate_status[1] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[0], 100u);
    SC_TEST_ASSERT_EQ_U64(locate_line[1], 500u);
}

static void line_directive_with_filename(void)
{
    PP_Options opts;

    pp_env_reset();
    locate_reset();
    pp_opts_init(&opts);
    opts.hook = locate_hook;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#line 200 \"foo.c\"\nz\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "z"));
    SC_TEST_ASSERT(locate_status[0] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[0], 200u);
}

static void line_invalid_number_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#line abc\nx\n",
                          NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

/* ---- directive errors ----------------------------------------------------------------- */

static void unknown_directive_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#foo\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    /* Unknown directives are consumed; nothing leaks. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void if_without_endif_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#if 1\nx\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void endif_without_if_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#endif\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
}

static void else_without_if_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#else\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
}

static void elif_without_if_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#elif 1\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
}

static void double_else_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 1\nx\n#else\ny\n#else\nz\n#endif\n",
                          NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void define_missing_name_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#define\nx\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void define_non_identifier_name_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define 1(x) y\nx\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void define_duplicate_params_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define F(a,a) a\nx\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void variadic_macro_named_unsupported(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define V(...)\n"
                          "#ifdef V\nbad\n#else\ngood\n#endif\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("variadic"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "good"));
}

static void defined_misuse_in_if_error(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if defined\n#endif\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("ok"), 1u);
}

/* ---- unsupported but recognized directives ---------------------------------------------- */

static void unsupported_warning_directive(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#warning heads up\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    /* The directive is consumed; its text never leaks. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void unsupported_elifdef(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n#elifdef A\nok\n#endif\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("elifdef"), 0u);
}

static void unsupported_elifndef(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n#elifndef B\nok\n#endif\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("elifndef"), 0u);
}

static void unsupported_embed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#embed \"pp_test_e.bin\"\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void unsupported_include_next(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include_next <pp_test_n.h>\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void unsupported_pragma_other(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#pragma mystery stuff\nok\n", NULL));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void unsupported_skipped_group_silent(void)
{
    pp_env_reset();
    /* Every NON NESTING unsupported directive is silently skipped
     * inside an untaken conditional group; the group still closes
     * correctly. (#elifdef/#elifndef are elif family: they select
     * branches, so they are diagnosed even here; see the
     * unsupported_elifdef / unsupported_elifndef tests.) */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n"
                          "#warning w\n"
                          "#embed \"f\"\n"
                          "#include_next <h>\n"
                          "#pragma mystery\n"
                          "#endif\n"
                          "ok\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

/* ---- null directive and line flags ------------------------------------------------------- */

static void null_directive_no_tokens(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#\n#\nx\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
}

static void bol_flag_integrity(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 42\nA\nx\nA\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    /* Macro owned tokens never carry BOL... */
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(!result_bol(0));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
    /* ...while the first source token of a following line does. */
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_bol(1));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[1].file_id,
                          g_result.main_file_id);
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(!result_bol(2));
    SC_TEST_ASSERT(result_spell_is(0, "42"));
    SC_TEST_ASSERT(result_spell_is(1, "x"));
    SC_TEST_ASSERT(result_spell_is(2, "42"));
}

/* ---- counters, spellings, lifetimes -------------------------------------------------------- */

static void counters_mixed_run(void)
{
    PP_Run run;
    SC_Token tok;
    uint32_t count_before;
    uint32_t count_mid;
    uint32_t count_final;
    size_t rest = 0u;
    size_t i;

    pp_env_reset();
    SC_TEST_ASSERT(pp_begin(&run, "build/pp_test_main.c",
                             "#define M 7\nM\n#error boom\nint y;\n",
                             NULL));
    count_before = sc_pp_token_count(run.pp);
    SC_TEST_ASSERT_EQ_U64(count_before, 0u);
    /* Pull exactly two tokens: the expansion of M and "int". */
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_KW_INT);
    count_mid = sc_pp_token_count(run.pp);
    SC_TEST_ASSERT_EQ_U64(count_mid - count_before, 2u);
    /* Drain the rest, including the first EOF. */
    for (;;) {
        SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
        if (tok.kind == SC_TOKEN_EOF) {
            break;
        }
        ++rest;
    }
    for (i = 0u; i < 2u; ++i) {
        SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_EOF);
    }
    count_final = sc_pp_token_count(run.pp);
    /* Two real tokens remain; the first EOF may or may not count. */
    SC_TEST_ASSERT(count_final >= count_mid + (uint32_t)rest);
    SC_TEST_ASSERT(count_final <= count_mid + (uint32_t)rest + 1u);
    /* The error counter tracks exactly what the sink observed. */
    SC_TEST_ASSERT_EQ_U64(sc_pp_error_count(run.pp), 1u);
    pp_end(&run);
    SC_TEST_ASSERT_EQ_U64(run.error_delta, 1u);
}

static void spelling_macro_arena_tokens(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "#define ID foo\nID\n",
                          NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT(result_spell_is(0, "foo"));

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define NUM 425\nNUM\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT(result_spell_is(0, "425"));
}

static void main_mapping_lifetime(void)
{
    PP_Options opts;

    pp_env_reset();
    lifetime_done = false;
    lifetime_ok = false;
    lifetime_len = 0u;
    pp_opts_init(&opts);
    opts.hook = lifetime_hook;
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "alpha beta\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "alpha"));
    /* After the full drain the preprocessor still resolves an early
     * main file spelling: mappings live until sc_pp_destroy. */
    SC_TEST_ASSERT(lifetime_ok);
    SC_TEST_ASSERT(pp_bytes_equal(lifetime_bytes, lifetime_len,
                                  "alpha", 5u));
}

/* ---- invalid arguments --------------------------------------------------------------------- */

static void invalid_arguments(void)
{
    PP_Run run;
    SC_Token tok;
    SC_String out;

    pp_env_reset();
    SC_TEST_ASSERT(sc_pp_create(NULL) == NULL);
    SC_TEST_ASSERT(sc_pp_next(NULL, &tok) != SC_OK);
    SC_TEST_ASSERT(pp_begin(&run, "build/pp_test_main.c", "x\n", NULL));
    /* Include paths must be configurable before the first pull. */
    SC_TEST_ASSERT(sc_pp_add_include_path(run.pp, pp_str("build")) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_pp_spelling(run.pp, NULL, &out) ==
                   SC_INVALID_ARGUMENT);
    /* The live stream still works after the invalid argument probes. */
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_IDENTIFIER);
    pp_end(&run);
}

/* ---- skipped groups, nested conditionals, and include edges ----------------- */

static void ifdef_nested_in_skipped_group_skips(void)
{
    pp_env_reset();
    /* FOO IS defined, so a nested group that WRONGLY evaluated its
     * #ifdef would deliver int leaked; instead the nesting state
     * machine pushes the nested group as skipping and nothing
     * leaks (C23 6.10.1: inside a skipped group only the nesting
     * directives are processed and no condition is evaluated). */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define FOO 1\n"
                          "#if 0\n"
                          "#ifdef FOO\n"
                          "int leaked;\n"
                          "#endif\n"
                          "#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("leaked"), 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

static void ifndef_nested_in_skipped_group_skips(void)
{
    pp_env_reset();
    /* Polarity twin: UNDEF is NOT defined, so a nested group that
     * WRONGLY evaluated its #ifndef would deliver int leaked; the
     * skipping push must suppress this direction too. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n"
                          "#ifndef UNDEF\n"
                          "int leaked;\n"
                          "#endif\n"
                          "#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("leaked"), 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

static void include_not_opened_inside_skipped_ifdef(void)
{
    pp_env_reset();
    /* The include sits inside a NESTED skipped group and names a
     * header that does not exist: it must never be opened, so the
     * run produces no diagnostic and no output at all. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n"
                          "#ifdef PP_TEST_MISSING\n"
                          "#include \"pp_test_missing.h\"\n"
                          "#endif\n"
                          "#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

static void define_in_skipped_group_inert(void)
{
    pp_env_reset();
    /* YES was defined BEFORE the group and the #undef inside it is
     * inert, so YES still expands to 1; NOPE was defined only
     * inside the skipped group, so it passes through as a plain
     * identifier instead of expanding to 2. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define YES 1\n"
                          "#if 0\n"
                          "#define NOPE 2\n"
                          "#undef YES\n"
                          "#endif\n"
                          "YES NOPE\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "NOPE"));
}

static void include_in_taken_elif_arm(void)
{
    pp_env_reset();
    /* The elif arm of an untaken #if is evaluated: the include
     * inside the taken arm opens and its tokens appear. */
    SC_TEST_ASSERT(create_test_file("build/pp_test_e.h",
                                    "int from_elif;\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if 0\n"
                          "#elif 1\n"
                          "#include \"pp_test_e.h\"\n"
                          "#endif\n"
                          "z\n", NULL));
    delete_test_file("build/pp_test_e.h");
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_spell_is(1, "from_elif"));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_SEMICOLON));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
}

static void include_cycle_depth_guard_bounded(void)
{
    pp_env_reset();
    /* Two headers without include guards include each other. The
     * nesting guard fires at the documented depth limit
     * (preprocessor.c SC_PP_MAX_INCLUDE_DEPTH 200) with the nesting
     * diagnostic, the include stack unwinds, and the run drains to a
     * repeating EOF: the run is bounded and can never hang the suite
     * (the drain stops at the documented 128 token cap). */
    SC_TEST_ASSERT(create_test_file("build/pp_test_cyc_a.h",
                                    "#include \"pp_test_cyc_b.h\"\n"));
    SC_TEST_ASSERT(create_test_file("build/pp_test_cyc_b.h",
                                    "#include \"pp_test_cyc_a.h\"\n"));
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#include \"pp_test_cyc_a.h\"\n", NULL));
    delete_test_file("build/pp_test_cyc_a.h");
    delete_test_file("build/pp_test_cyc_b.h");
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("nesting"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

/* ---- define shape: lparen adjacency and phase 2 splices --------------------- */

static void define_lparen_adjacency(void)
{
    pp_env_reset();
    /* A space between the macro name and the '(' makes F OBJECT
     * like: F expands to ( x ) y, and a following F(1) is not an
     * invocation, so the parens of F(1) pass through after the
     * expansion (C23 6.10.5 lparen rule). */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define F (x) y\n"
                          "F\n"
                          "F(1)\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    /* F expands to four tokens, then F(1) repeats them plus the
     * source ( 1 ) tokens that pass through: eleven tokens in
     * total. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 11u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_LPAREN));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "x"));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_RPAREN));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(3, "y"));
    SC_TEST_ASSERT(result_kind_is(4, SC_TOKEN_LPAREN));
    SC_TEST_ASSERT(result_kind_is(5, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(5, "x"));
    SC_TEST_ASSERT(result_kind_is(6, SC_TOKEN_RPAREN));
    SC_TEST_ASSERT(result_kind_is(7, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(7, "y"));
    SC_TEST_ASSERT(result_kind_is(8, SC_TOKEN_LPAREN));
    SC_TEST_ASSERT(result_kind_is(9, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(9, "1"));
    SC_TEST_ASSERT(result_kind_is(10, SC_TOKEN_RPAREN));
}

static void define_spliced_lparen_function_like(void)
{
    pp_env_reset();
    /* C23 phase 2 joins backslash newline pairs BEFORE directive
     * processing: the splice between the macro name and the '('
     * still forms a function like macro (the pp's adjacency test
     * accepts splice only bytes and the spell resolver serves the
     * joined spelling; gcc agrees: G(1) expands to [ 1 ]). */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define G\\\n"
                          "(x) [x]\n"
                          "G(1)\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_LBRACKET));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(1, "1"));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_RBRACKET));
}

/* ---- #line operand expansion and directive operand syntax ------------------- */

static void line_operands_macro_expanded(void)
{
    PP_Options opts;

    pp_env_reset();
    locate_reset();
    pp_opts_init(&opts);
    opts.hook = locate_hook;
    /* The #line pp-tokens are macro expanded before interpretation
     * (C23 6.10.1, the same treatment as #if): #line LN reports
     * line 300 for the following line, and the digit sequence
     * plus string literal form is accepted too. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define LN 300\n"
                          "#line LN\n"
                          "x\n"
                          "#line 500 \"z.c\"\n"
                          "y\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
    SC_TEST_ASSERT(result_spell_is(1, "y"));
    SC_TEST_ASSERT(locate_status[0] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[0], 300u);
    SC_TEST_ASSERT(locate_status[1] == SC_OK);
    SC_TEST_ASSERT_EQ_U64(locate_line[1], 500u);
}

static void line_extra_tokens_diagnosed(void)
{
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#line 5 \"f.c\" junk\n"
                          "ok\n", NULL));
    /* The digit sequence and file name are valid; the third token
     * is diagnosed and the directive still recovers. */
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 1u);
    SC_TEST_ASSERT(last_error_contains("extra tokens after"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void extra_tokens_after_operands_diagnosed(void)
{
    pp_env_reset();
    /* One run enumerating all four operand syntax rules: each of
     * '#undef A B', '#ifdef A B', '#else y', and '#endif x' emits
     * exactly one "extra tokens after" diagnostic, the groups
     * still open and close, and the later text still arrives. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define A 1\n"
                          "#undef A B\n"
                          "#ifdef A B\n"
                          "#endif\n"
                          "#if 1\n"
                          "x\n"
                          "#else y\n"
                          "#endif x\n"
                          "ok\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 4u);
    SC_TEST_ASSERT(last_error_contains("extra tokens after"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "x"));
    SC_TEST_ASSERT(result_spell_is(1, "ok"));
}

/* ---- error resynchronization and CLI operands -------------------------------- */

static void engine_error_resync_via_sc_ok(void)
{
    pp_env_reset();
    /* The contract fix: an engine SC_ERROR maps to SC_OK with an
     * SC_TOKEN_ERROR token (preprocessor.h sc_pp_next). The wrong
     * argument count is diagnosed, the invocation tokens were
     * consumed as syntax, and the stream continues with the ';' and
     * later tokens; EOF still repeats. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define M(a) [a]\n"
                          "int M(1,2);\n"
                          "z\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.non_ok_status, 0u);
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 4u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_KW_INT));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_ERROR));
    SC_TEST_ASSERT(result_kind_is(2, SC_TOKEN_SEMICOLON));
    SC_TEST_ASSERT(result_kind_is(3, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(3, "z"));
    SC_TEST_ASSERT_EQ_U64(g_result.eof_extra_bad, 0u);
}

static void undef_invalid_name_cli_diagnosed(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    opts.cli_defines[0] = "PPX";
    opts.cli_define_count = 1u;
    opts.cli_undefs[0] = "9bad";
    opts.cli_undefs[1] = "PPX";
    opts.cli_undef_count = 2u;
    /* The invalid -U name is diagnosed during the first pull (the
     * start sequence applies the queued undefs), and the VALID
     * undef still applies: PPX is gone and passes through as a
     * plain identifier. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#ifdef PPX\n"
                          "bad\n"
                          "#else\n"
                          "good\n"
                          "#endif\n"
                          "PPX\n", &opts));
    SC_TEST_ASSERT(g_result.error_delta >= 1u);
    SC_TEST_ASSERT(last_error_contains("invalid command-line macro name"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "good"));
    SC_TEST_ASSERT(result_kind_is(1, SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(result_spell_is(1, "PPX"));
    SC_TEST_ASSERT_EQ_U64(g_result.tokens[1].file_id,
                          g_result.main_file_id);
}

static void in_skipped_group_negative(void)
{
    PP_Options opts;

    pp_env_reset();
    saw_in_skipped = false;
    pp_opts_init(&opts);
    opts.hook = skip_flag_hook;
    /* A run with no conditionals must never observe the skipped
     * group flag, from the sink window or any drain pull. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", "a b c\n", &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(!saw_in_skipped);
}

/* ---- spliced directive lines and keyword operands ---------------------------- */

static void spliced_directive_line_diagnosed(void)
{
    pp_env_reset();
    /* C23 phase 2 joins backslash newline pairs before directive
     * processing: a directive NAME split by a splice executes (the
     * spell resolver serves the joined spelling; gcc agrees and
     * defines S). */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#def\\\n"
                          "ine S 1\n"
                          "S\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_kind_is(0, SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(0, "1"));

    /* An #error whose MESSAGE text spans a splice is recognized
     * (the directive name is unspliced) and emits exactly ONE
     * diagnostic; the raw joined message retains the splice bytes
     * and the following text still arrives. */
    pp_env_reset();
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#error spl\\\n"
                          "iced boom\n"
                          "ok\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 1u);
    SC_TEST_ASSERT(last_error_contains("boom"));
    SC_TEST_ASSERT_EQ_U64(g_result.count, 1u);
    SC_TEST_ASSERT(result_spell_is(0, "ok"));
}

static void pp_keyword_operands_evaluate(void)
{
    pp_env_reset();
    /* C23 6.10.1p4 through the full pp: every remaining keyword
     * except true and false evaluates as 0 after macro
     * replacement, so both #if int and #if bool take the else arm
     * with no diagnostic. */
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#if int\n"
                          "kw_int\n"
                          "#else\n"
                          "else_arm\n"
                          "#endif\n"
                          "#if bool\n"
                          "kw_bool\n"
                          "#else\n"
                          "else2\n"
                          "#endif\n", NULL));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.count, 2u);
    SC_TEST_ASSERT(result_spell_is(0, "else_arm"));
    SC_TEST_ASSERT(result_spell_is(1, "else2"));
    SC_TEST_ASSERT_EQ_U64(result_count_spell("kw_int"), 0u);
    SC_TEST_ASSERT_EQ_U64(result_count_spell("kw_bool"), 0u);
}

/* ---- wave 3: spellings beyond the removed fixed windows ------------------ */

/* Appends count copies of ch at dst+used; returns the new used
 * length. Every caller sizes its own buffer for the request. */
static size_t pp_append_run(char *dst, size_t used, char ch, size_t count)
{
    size_t i;

    for (i = 0u; i < count; ++i) {
        dst[used + i] = ch;
    }
    return used + count;
}

/* Appends total copies of ch at dst+used with a backslash newline
 * splice after every run bytes (never a trailing splice), so the
 * emitted body deslices to exactly total logical bytes (C23
 * phase 2). Returns the new used length. */
static size_t pp_append_spliced(char *dst, size_t used, char ch,
                                size_t total, size_t run)
{
    size_t emitted = 0u;

    while (emitted < total) {
        size_t n = total - emitted;
        size_t i;

        if (n > run) {
            n = run;
        }
        for (i = 0u; i < n; ++i) {
            dst[used++] = ch;
        }
        emitted += n;
        if (emitted < total) {
            dst[used++] = '\\';
            dst[used++] = '\n';
        }
    }
    return used;
}

/*
 * Long input buffers for the wave 3 spelling tests. Both tests
 * bypass the shared run_pp drain on purpose: its 64 byte spelling
 * copy cannot represent a view beyond the removed 4096 byte
 * window, and a despliced view is valid only until the next
 * sc_pp_spelling call, so the views are compared in place right
 * after each resolution.
 */
#define PP_SPLICE_RUN 64u
#define PP_DESPLICE_A 4200u
#define PP_DESPLICE_B 4600u
#define PP_PASTE_HALF 2050u
#define PP_PASTE_JOIN (2u * PP_PASTE_HALF) /* 4100 > 4096 */

/* 4200 + 65 splices + space + 4600 + 71 splices + newline + NUL
 * stay far below 16 KiB. */
static char pp_long_content[16384u];
static char pp_desplice_expect_a[PP_DESPLICE_A];
static char pp_desplice_expect_b[PP_DESPLICE_B];
static char pp_paste_content[64u + 2u * PP_PASTE_HALF];
static char pp_paste_expected[PP_PASTE_JOIN];

static void desplice_exact_beyond_old_window(void)
{
    PP_Run run;
    PP_Options opts;
    SC_Token tok;
    SC_String view;
    size_t used = 0u;
    uint32_t errors_before;

    pp_env_reset();
    pp_opts_init(&opts);
    errors_before = test_diag_errors;

    used = pp_append_spliced(pp_long_content, used, 'a', PP_DESPLICE_A,
                             PP_SPLICE_RUN);
    pp_long_content[used++] = ' ';
    used = pp_append_spliced(pp_long_content, used, 'b', PP_DESPLICE_B,
                             PP_SPLICE_RUN);
    pp_long_content[used++] = '\n';
    pp_long_content[used] = '\0';
    (void)pp_append_run(pp_desplice_expect_a, 0u, 'a', PP_DESPLICE_A);
    (void)pp_append_run(pp_desplice_expect_b, 0u, 'b', PP_DESPLICE_B);

    /* C3 (preprocessor.h sc_pp_spelling): backslash newline
     * spliced spellings are served EXACT for any length. The wave
     * 2 resolver returned the RAW slice (backslashes and newlines
     * included) whenever the despliced length exceeded its fixed
     * 4096 byte window; wave 3 deslices into an exact size per
     * call scratch allocation. */
    SC_TEST_ASSERT(pp_begin(&run, "build/pp_test_main.c", pp_long_content,
                            &opts));
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_pp_spelling(run.pp, &tok, &view) == SC_OK);
    /* Consume immediately: the view dies at the next spelling
     * call (narrowed wave 3 contract). */
    SC_TEST_ASSERT_EQ_U64(view.length, PP_DESPLICE_A);
    SC_TEST_ASSERT(pp_bytes_equal(view.data, view.length,
                                  pp_desplice_expect_a, PP_DESPLICE_A));

    /* The second spliced token resolves exactly as well: the per
     * call scratch is reused, and the second request is LARGER
     * than the first, so a stale window sized for token one
     * cannot serve it. */
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_pp_spelling(run.pp, &tok, &view) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(view.length, PP_DESPLICE_B);
    SC_TEST_ASSERT(pp_bytes_equal(view.data, view.length,
                                  pp_desplice_expect_b, PP_DESPLICE_B));

    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_EOF);
    pp_end(&run);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, errors_before);
}

static void paste_long_relex(void)
{
    PP_Run run;
    PP_Options opts;
    SC_Token tok;
    SC_String view;
    size_t used = 0u;
    uint32_t errors_before;

    pp_env_reset();
    pp_opts_init(&opts);
    errors_before = test_diag_errors;

    used += pp_copy_bounded(pp_paste_content + used,
                            sizeof(pp_paste_content) - used,
                            "#define CAT(a,b) a##b\n",
                            pp_strlen("#define CAT(a,b) a##b\n"));
    used += pp_copy_bounded(pp_paste_content + used,
                            sizeof(pp_paste_content) - used, "CAT(",
                            pp_strlen("CAT("));
    used = pp_append_run(pp_paste_content, used, 'a', PP_PASTE_HALF);
    used = pp_append_run(pp_paste_content, used, ',', 1u);
    used = pp_append_run(pp_paste_content, used, 'b', PP_PASTE_HALF);
    used = pp_append_run(pp_paste_content, used, ')', 1u);
    used = pp_append_run(pp_paste_content, used, '\n', 1u);
    pp_paste_content[used] = '\0';
    used = pp_append_run(pp_paste_expected, 0u, 'a', PP_PASTE_HALF);
    (void)pp_append_run(pp_paste_expected, used, 'b', PP_PASTE_HALF);

    /* C3: the ## relex callback accepts spellings of any length
     * (the wave 2 core rejected joins over its 4096 byte relex
     * window as invalid pastes). End to end through the pp, a
     * 4100 byte join of two 2050 byte identifier arguments must
     * deliver ONE identifier token with the exact joined bytes. */
    SC_TEST_ASSERT(pp_begin(&run, "build/pp_test_main.c", pp_paste_content,
                            &opts));
    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tok.file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT(sc_pp_spelling(run.pp, &tok, &view) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(view.length, PP_PASTE_JOIN);
    SC_TEST_ASSERT(pp_bytes_equal(view.data, view.length,
                                  pp_paste_expected, PP_PASTE_JOIN));

    SC_TEST_ASSERT(sc_pp_next(run.pp, &tok) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(tok.kind, SC_TOKEN_EOF);
    pp_end(&run);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, errors_before);
}

/*
 * Spliced NON-identifier tokens through the macro engine (review
 * board W3C3-R2 F1 regression): a backslash newline splice inside a
 * string literal (a #define body), inside a stringize argument, and
 * inside a paste argument (a pp-number). The engine copies the
 * DESPLICED logical spelling but the pre-fix code recorded the RAW
 * source span length, so every later view read past the stored
 * payload (bleeding the next stream bytes or failing the bounds
 * check). All three spellings must resolve exactly, with no
 * diagnostics, and the following macro's stored bytes must stay
 * intact (no bleed).
 */
static void spliced_literal_macro_tokens(void)
{
    PP_Options opts;

    pp_env_reset();
    pp_opts_init(&opts);
    SC_TEST_ASSERT(run_pp("build/pp_test_main.c",
                          "#define S \"a\\\nb\"\n"
                          "#define STR(x) #x\n"
                          "#define CAT(a,b) a##b\n"
                          "S\n"
                          "STR(\"p\\\nq\")\n"
                          "CAT(1\\\n2, 3)\n",
                          &opts));
    SC_TEST_ASSERT_EQ_U64(g_result.error_delta, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.non_ok_status, 0u);
    SC_TEST_ASSERT_EQ_U64(g_result.bad_spelling, 0u);
    /* Three delivered tokens: the body literal `"ab"`, the
     * stringized argument `"\"pq\""` (quotes escaped), and the
     * pasted pp-number `123`. */
    SC_TEST_ASSERT_EQ_U64(g_result.count, 3u);
    SC_TEST_ASSERT(result_kind_is(0u, (uint16_t)SC_TOKEN_STRING_CONST));
    SC_TEST_ASSERT(result_spell_is(0u, "\"ab\""));
    SC_TEST_ASSERT(result_kind_is(1u, (uint16_t)SC_TOKEN_STRING_CONST));
    SC_TEST_ASSERT(result_spell_is(1u, "\"\\\"pq\\\"\""));
    SC_TEST_ASSERT(result_kind_is(2u, (uint16_t)SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(result_spell_is(2u, "123"));
}

/* ---- suite ------------------------------------------------------------------------------------ */
/*
 * Wave 4 fuzz finding (custom23, pp_undef_redefine template): after
 * #undef and a same-name #define, the -E stream served the DEAD
 * body (int b[V] expanded to the old 4; an #if on the new value
 * skipped its group). The macro table fix (sc_map_get) is pinned by
 * tests/preprocessor/macro_test.c; this end-to-end case pins the
 * observable -E behavior and fails against the pre-fix compiler.
 */
static void undef_redefine_e_stream_serves_new_body(void)
{
    static const char source[] =
        "#define V 4\n"
        "int a[V];\n"
        "#undef V\n"
        "#define V 17\n"
        "#if V > 9\n"
        "int b[V];\n"
        "#endif\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    SC_TEST_ASSERT(g_result.count >= 12u); /* both declarations */
    {
        size_t i;
        bool saw4 = false;
        bool saw17 = false;

        for (i = 0u; i < g_result.count; ++i) {
            if (g_result.tokens[i].kind == SC_TOKEN_PP_NUMBER &&
                g_result.spelling_lengths[i] == 1u &&
                g_result.spellings[i][0] == '4') {
                saw4 = true;
            }
            if (g_result.tokens[i].kind == SC_TOKEN_PP_NUMBER &&
                g_result.spelling_lengths[i] == 2u &&
                g_result.spellings[i][0] == '1' &&
                g_result.spellings[i][1] == '7') {
                saw17 = true;
            }
        }
        SC_TEST_ASSERT(saw4);
        SC_TEST_ASSERT(saw17);
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)g_result.pp_error_count, 0u);
}

/*
 * Wave 4 corpus finding, end to end: an object-like body with ##
 * pastes in the -E stream (C23 6.10.5.3; GCC emits "ab").
 */
static void object_like_paste_e_stream(void)
{
    static const char source[] =
        "#define GLUE a ## b\n"
        "int GLUE;\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    {
        size_t i;
        bool saw_paste_token = false;
        bool saw_ab = false;

        for (i = 0u; i < g_result.count; ++i) {
            if (g_result.tokens[i].kind == SC_TOKEN_HASHHASH) {
                saw_paste_token = true;
            }
            if (g_result.tokens[i].kind == SC_TOKEN_IDENTIFIER &&
                g_result.spelling_lengths[i] == 2u &&
                g_result.spellings[i][0] == 'a' &&
                g_result.spellings[i][1] == 'b') {
                saw_ab = true;
            }
        }
        SC_TEST_ASSERT(!saw_paste_token);
        SC_TEST_ASSERT(saw_ab);
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)g_result.pp_error_count, 0u);
}

/*
 * Wave 4 fuzz finding (C23 6.10.5.1p4): stringize spelling preserves
 * the SOURCE spacing of the raw argument — a blank space appears
 * exactly where whitespace sat between argument tokens, and none is
 * invented between adjacent tokens. `PAIR(N)` expanding through
 * `STR(JOIN(x, x))` must spell "JOIN(7, 7)" (GCC byte identical),
 * not "JOIN ( 7 , 7 )".
 */
static void stringize_preserves_source_spacing_e_stream(void)
{
    static const char source[] =
        "#define JOIN(a, b) a ## b\n"
        "#define STR(x) #x\n"
        "#define PAIR(x) STR(JOIN(x, x))\n"
        "#define N 7\n"
        "static_assert(1, PAIR(N));\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    {
        size_t i;
        bool saw_string = false;

        for (i = 0u; i < g_result.count; ++i) {
            if (g_result.tokens[i].kind == SC_TOKEN_STRING_CONST) {
                const char *view = g_result.spellings[i];
                size_t len = g_result.spelling_lengths[i];

                saw_string = true;
                /* "JOIN(7, 7)" with the quotes: 12 bytes, no space
                 * after JOIN and single spaces at the source's two
                 * whitespace occurrences. */
                SC_TEST_ASSERT_EQ_U64((uint64_t)len, 12u);
                SC_TEST_ASSERT(view[0] == '"');
                SC_TEST_ASSERT(view[1] == 'J' && view[2] == 'O' &&
                               view[3] == 'I' && view[4] == 'N');
                SC_TEST_ASSERT(view[5] == '(' && view[6] == '7' &&
                               view[7] == ',' && view[8] == ' ' &&
                               view[9] == '7' && view[10] == ')');
                SC_TEST_ASSERT(view[11] == '"');
            }
        }
        SC_TEST_ASSERT(saw_string);
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)g_result.pp_error_count, 0u);
}


/*
 * Wave 4 rawbytes campaign finding: an erroneous token (unterminated
 * character constant) in a #define replacement list latched the
 * sticky resource fatal and -E exited 3 (resource) instead of 2
 * (diagnosed). The lexer-source pull (both the fresh and the
 * function-like-lookahead pushback branches) now classifies the
 * erroneous token as a diagnosed lexical error.
 */
static void define_body_error_token_is_diagnosed(void)
{
    static const char source[] =
        "#define T'EXT(x) # x\n"
        "int y;\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    /* One lexical diagnostic; the resource path never engaged. */
    SC_TEST_ASSERT(g_result.pp_error_count >= 1u);
    /* The stream still drains to EOF (the drain contract). */
    {
        size_t i;
        bool saw_y = false;

        for (i = 0u; i < g_result.count; ++i) {
            if (g_result.tokens[i].kind == SC_TOKEN_IDENTIFIER &&
                g_result.spelling_lengths[i] == 1u &&
                g_result.spellings[i][0] == 'y') {
                saw_y = true;
            }
        }
        SC_TEST_ASSERT(saw_y);
    }
}

/*
 * Wave 4 rawbytes campaign finding: an erroneous token CAPTURED into
 * a macro argument (an unterminated u8" literal spliced mid
 * invocation) took the zero-length-spelling path in the ownership
 * copy; the zero-byte arena request (NULL by contract) was misread
 * as exhaustion and latched the resource fatal. The capture now
 * stores the empty spelling.
 */
static void argument_error_token_captures_cleanly(void)
{
    static const char source[] =
        "#define JOIN(a, b) a ## b\n"
        "int joined[JOIN(LIu8\"MIT, 2)];\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    /* Diagnosed (the unterminated literal), never a resource latch:
     * the drain completed, so pp_error_count reflects the lexical
     * diagnostic and the run did not abort. */
    SC_TEST_ASSERT(g_result.pp_error_count >= 1u);
}


/*
 * Review board W4-R1 F16 (GCC-probed): the stringized token takes
 * the # body position's whitespace context, so a chained stringize
 * reproduces the source spacing exactly: W(D(1)) spells
 * "y \"1\"" (GCC byte identical), not "y\"1\"".
 */
static void chained_stringize_keeps_hash_context(void)
{
    static const char source[] =
        "#define W(x) #x\n"
        "#define D(x) W(y #x)\n"
        "const char *s = D(1);\n";

    SC_TEST_ASSERT(run_pp("build/pp_test_main.c", source, NULL));
    {
        size_t i;
        bool saw = false;

        for (i = 0u; i < g_result.count; ++i) {
            if (g_result.tokens[i].kind == SC_TOKEN_STRING_CONST &&
                g_result.spelling_lengths[i] >= 8u) {
                const char *v = g_result.spellings[i];

                /* "y \"1\"": quote, y, SPACE, backslash, quote —
                 * the space before the # must survive the chain. */
                if (v[0] == '"' && v[1] == 'y' && v[2] == ' ' &&
                    v[3] == '\\' && v[4] == '"') {
                    saw = true;
                }
            }
        }
        SC_TEST_ASSERT(saw);
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)g_result.pp_error_count, 0u);
}



const SC_Test sc_preprocessor_test_table[] = {
    {"preprocessor/chained_stringize_hash_context",
      chained_stringize_keeps_hash_context},
    {"preprocessor/define_body_error_token_diagnosed",
      define_body_error_token_is_diagnosed},
    {"preprocessor/argument_error_token_captures_cleanly",
      argument_error_token_captures_cleanly},
    {"preprocessor/undef_redefine_e_stream",
      undef_redefine_e_stream_serves_new_body},
    {"preprocessor/object_like_paste_e_stream",
      object_like_paste_e_stream},
    {"preprocessor/stringize_preserves_source_spacing_e_stream",
      stringize_preserves_source_spacing_e_stream},
    { "pp/suite_setup", pp_suite_setup },
    { "pp/pass_through_plain_text", pass_through_plain_text },
    { "pp/object_macro_repeats_expansion", object_macro_repeats_expansion },
    { "pp/spliced_literal_macro_tokens", spliced_literal_macro_tokens },
    { "pp/object_macro_multi_token_body", object_macro_multi_token_body },
    { "pp/object_macro_empty_body", object_macro_empty_body },
    { "pp/object_macro_in_context", object_macro_in_context },
    { "pp/function_macro_substitutes_args", function_macro_substitutes_args },
    { "pp/function_macro_stringize", function_macro_stringize },
    { "pp/function_macro_paste", function_macro_paste },
    { "pp/function_macro_wrong_arg_count_recovers",
      function_macro_wrong_arg_count_recovers },
    { "pp/undef_removes_macro", undef_removes_macro },
    { "pp/undef_non_macro_silent", undef_non_macro_silent },
    { "pp/redefine_identical_allowed", redefine_identical_allowed },
    { "pp/redefine_different_error_keeps_original",
      redefine_different_error_keeps_original },
    { "pp/conditional_true_arm", conditional_true_arm },
    { "pp/conditional_false_arm_else", conditional_false_arm_else },
    { "pp/conditional_ifdef_ifndef_combos", conditional_ifdef_ifndef_combos },
    { "pp/conditional_nested_three_deep", conditional_nested_three_deep },
    { "pp/conditional_elif_middle_arm", conditional_elif_middle_arm },
    { "pp/conditional_elif_after_taken_arm_suppressed",
      conditional_elif_after_taken_arm_suppressed },
    { "pp/error_suppressed_in_skipped_group",
      error_suppressed_in_skipped_group },
    { "pp/in_skipped_group_flag_observed", in_skipped_group_flag_observed },
    { "pp/if_division_by_zero_live_error", if_division_by_zero_live_error },
    { "pp/if_object_macro_expression", if_object_macro_expression },
    { "pp/if_function_macro_expression", if_function_macro_expression },
    { "pp/if_defined_or_short_circuit", if_defined_or_short_circuit },
    { "pp/if_defined_both_forms", if_defined_both_forms },
    { "pp/object_macro_hash_body_diagnosed", object_macro_hash_body_diagnosed },
    { "pp/directive_from_expansion_not_executed",
      directive_from_expansion_not_executed },
    { "pp/include_quoted_from_including_dir",
      include_quoted_from_including_dir },
    { "pp/include_angle_via_search_path", include_angle_via_search_path },
    { "pp/include_quoted_via_search_path", include_quoted_via_search_path },
    { "pp/include_angle_ignores_including_dir",
      include_angle_ignores_including_dir },
    { "pp/include_missing_names_file", include_missing_names_file },
    { "pp/include_guard_idiom", include_guard_idiom },
    { "pp/pragma_once_header_included_twice", pragma_once_header_included_twice },
    { "pp/include_nested_order", include_nested_order },
    { "pp/include_in_skipped_group_not_opened",
      include_in_skipped_group_not_opened },
    { "pp/pragma_once_self_include_main", pragma_once_self_include_main },
    { "pp/cli_define_bare_name_is_one", cli_define_bare_name_is_one },
    { "pp/cli_define_value_tokens", cli_define_value_tokens },
    { "pp/cli_define_empty_value", cli_define_empty_value },
    { "pp/cli_undef_after_define", cli_undef_after_define },
    { "pp/cli_undef_never_defined_silent", cli_undef_never_defined_silent },
    { "pp/error_directive_message_text", error_directive_message_text },
    { "pp/line_directive_sets_line", line_directive_sets_line },
    { "pp/line_directive_chains", line_directive_chains },
    { "pp/line_directive_with_filename", line_directive_with_filename },
    { "pp/line_invalid_number_error", line_invalid_number_error },
    { "pp/unknown_directive_error", unknown_directive_error },
    { "pp/if_without_endif_error", if_without_endif_error },
    { "pp/endif_without_if_error", endif_without_if_error },
    { "pp/else_without_if_error", else_without_if_error },
    { "pp/elif_without_if_error", elif_without_if_error },
    { "pp/double_else_error", double_else_error },
    { "pp/define_missing_name_error", define_missing_name_error },
    { "pp/define_non_identifier_name_error",
      define_non_identifier_name_error },
    { "pp/define_duplicate_params_error", define_duplicate_params_error },
    { "pp/variadic_macro_named_unsupported", variadic_macro_named_unsupported },
    { "pp/defined_misuse_in_if_error", defined_misuse_in_if_error },
    { "pp/unsupported_warning_directive", unsupported_warning_directive },
    { "pp/unsupported_elifdef", unsupported_elifdef },
    { "pp/unsupported_elifndef", unsupported_elifndef },
    { "pp/unsupported_embed", unsupported_embed },
    { "pp/unsupported_include_next", unsupported_include_next },
    { "pp/unsupported_pragma_other", unsupported_pragma_other },
    { "pp/unsupported_skipped_group_silent", unsupported_skipped_group_silent },
    { "pp/null_directive_no_tokens", null_directive_no_tokens },
    { "pp/bol_flag_integrity", bol_flag_integrity },
    { "pp/counters_mixed_run", counters_mixed_run },
    { "pp/spelling_macro_arena_tokens", spelling_macro_arena_tokens },
    { "pp/main_mapping_lifetime", main_mapping_lifetime },
    { "pp/invalid_arguments", invalid_arguments },
    { "pp/ifdef_nested_in_skipped_group_skips",
      ifdef_nested_in_skipped_group_skips },
    { "pp/ifndef_nested_in_skipped_group_skips",
      ifndef_nested_in_skipped_group_skips },
    { "pp/include_not_opened_inside_skipped_ifdef",
      include_not_opened_inside_skipped_ifdef },
    { "pp/define_in_skipped_group_inert", define_in_skipped_group_inert },
    { "pp/include_in_taken_elif_arm", include_in_taken_elif_arm },
    { "pp/include_cycle_depth_guard_bounded",
      include_cycle_depth_guard_bounded },
    { "pp/define_lparen_adjacency", define_lparen_adjacency },
    { "pp/define_spliced_lparen_function_like",
      define_spliced_lparen_function_like },
    { "pp/line_operands_macro_expanded", line_operands_macro_expanded },
    { "pp/line_extra_tokens_diagnosed", line_extra_tokens_diagnosed },
    { "pp/extra_tokens_after_operands_diagnosed",
      extra_tokens_after_operands_diagnosed },
    { "pp/engine_error_resync_via_sc_ok", engine_error_resync_via_sc_ok },
    { "pp/undef_invalid_name_cli_diagnosed",
      undef_invalid_name_cli_diagnosed },
    { "pp/in_skipped_group_negative", in_skipped_group_negative },
    { "pp/spliced_directive_line_diagnosed",
      spliced_directive_line_diagnosed },
    { "pp/pp_keyword_operands_evaluate", pp_keyword_operands_evaluate },
    { "pp/desplice_exact_beyond_old_window",
      desplice_exact_beyond_old_window },
    { "pp/paste_long_relex", paste_long_relex },
};

const size_t sc_preprocessor_test_table_count =
    sizeof(sc_preprocessor_test_table) / sizeof(sc_preprocessor_test_table[0]);
