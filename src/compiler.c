/*
 * spaceyC compilation driver (design sections 10.1 to 10.3).
 *
 * Wave 1 implements exactly one working mode: -fsyntax-only runs the
 * source manager and lexer over the input file, streams diagnostics,
 * and reports token counts under --stats. Every other option listed
 * in design section 10.1 that is not implemented in wave 1 is
 * rejected with a precise "unimplemented" diagnostic; nothing is
 * silently ignored (design section 0.2).
 *
 * No stdio, no malloc, no VLAs. Output goes through write(2) with a
 * hand-rolled u64-to-decimal formatter (design section 4.9 forbids
 * buffered stdio in the compiler core).
 */

#include "compiler.h"

#include "scstd/diagnostic.h"
#include "scstd/string.h"
#include "lexer.h"
#include "source.h"

#include <stddef.h>
#include <unistd.h> /* write(2) */

/*
 * Local strlen/strcmp replacements: scstd/string.h works on SC_String
 * slices; the CLI needs a few null-terminated argv comparisons and
 * cannot pull in <string.h> hidden-buffering concerns (audit forbids
 * stdio only; plain string.h is allowed, but hand-rolled versions
 * keep every byte inspected explicit and audit-clean).
 */
static size_t sc_cstr_len(const char *text)
{
    const char *cursor = text;

    while (*cursor != '\0') {
        ++cursor;
    }
    return (size_t)(cursor - text);
}

static bool sc_cstr_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool sc_cstr_starts(const char *text, const char *prefix, size_t prefix_len)
{
    size_t i;

    for (i = 0u; i < prefix_len; ++i) {
        if (text[i] == '\0' || text[i] != prefix[i]) {
            return false;
        }
    }
    return true;
}

#define SC_PROGNAME "spaceyc"
#define SC_VERSION_TEXT "spaceyC version 0.1.0 (spaceyc0 subset, wave 1: M0+M1)"
#define SC_USAGE_TEXT \
    "usage: " SC_PROGNAME " [-std=spaceyc0] -fsyntax-only INPUT [-o FILE] [--stats]\n" \
    "       " SC_PROGNAME " --version | -h | --help\n" \
    "implemented in wave 1: -std=spaceyc0, -fsyntax-only, -o FILE (unused),\n" \
    "-O0, -g0, --stats, --version, -h/--help\n" \
    "all other design section 10.1 options are diagnosed as unimplemented\n"

static void sc_out_str(const char *text);
static void sc_out_u64(uint64_t value);

/* ------------------------------------------------------------------ */
/* write(2) output helpers (no printf family)                          */
/* ------------------------------------------------------------------ */

static void sc_out_all(const void *data, size_t size)
{
    const unsigned char *cursor = (const unsigned char *)data;

    while (size > 0u) {
        ssize_t written = write(STDOUT_FILENO, cursor, size);
        if (written <= 0) {
            return;
        }
        cursor += (size_t)written;
        size -= (size_t)written;
    }
}

static void sc_out_str(const char *text)
{
    sc_out_all(text, sc_cstr_len(text));
}

static void sc_out_u64(uint64_t value)
{
    char digits[20]; /* max uint64_t is 20 decimal digits */
    size_t count = 0u;

    do {
        digits[count] = (char)('0' + (value % 10u));
        value /= 10u;
        ++count;
    } while (value != 0u);

    {
        char out[20];
        size_t end = 0u;

        while (count > 0u) {
            --count;
            out[end] = digits[count];
            ++end;
        }
        sc_out_all(out, end);
    }
}

/* Emits a CLI-level diagnostic with no source location. */
static void sc_cli_error(SC_String message)
{
    SC_SourceLocation nowhere = {0u, 0u, 0u};

    sc_diag_emit(SC_DIAG_ERROR, nowhere, message);
}

static void sc_cli_error_literal(const char *text)
{
    SC_String message = {text, sc_cstr_len(text)};

    sc_cli_error(message);
}

/* ------------------------------------------------------------------ */
/* Argument parsing (design section 10.1)                              */
/* ------------------------------------------------------------------ */

static bool sc_arg_is(const char *arg, const char *literal)
{
    return sc_cstr_equal(arg, literal);
}

static bool sc_arg_starts(const char *arg, const char *prefix, size_t prefix_len)
{
    return sc_cstr_starts(arg, prefix, prefix_len);
}

static void sc_opt_unimplemented(const char *option, const char *what)
{
    char buf[192];
    size_t used = 0u;
    size_t i = 0u;

    /* "option ': 'what" is not yet implemented in wave 1" */
    static const char mid[] = ": ";
    static const char tail[] = " is not implemented in wave 1";
    static const char head[] = "option ";

    while (head[i] != '\0') {
        buf[used++] = head[i++];
    }
    i = 0u;
    while (option[i] != '\0' && used < sizeof(buf) - 1u) {
        buf[used++] = option[i++];
    }
    i = 0u;
    while (mid[i] != '\0' && used < sizeof(buf) - 1u) {
        buf[used++] = mid[i++];
    }
    i = 0u;
    while (what[i] != '\0' && used < sizeof(buf) - 1u) {
        buf[used++] = what[i++];
    }
    i = 0u;
    while (tail[i] != '\0' && used < sizeof(buf) - 1u) {
        buf[used++] = tail[i++];
    }
    buf[used] = '\0';

    sc_cli_error_literal(buf);
}

static void sc_usage_error(const char *message)
{
    sc_cli_error_literal(message);
    sc_out_str("usage: " SC_PROGNAME " [options] INPUT\n");
}

SC_ExitCode sc_parse_arguments(int argc, char **argv, SC_Options *options)
{
    const char *input = NULL;
    const char *output = NULL;
    bool syntax_only = false;
    bool stats = false;
    uint8_t opt_level = 0u;
    size_t i;

    if (options == NULL || (argc > 1 && argv == NULL)) {
        return SC_EXIT_USAGE;
    }
    *options = (SC_Options){0};

    if (argc < 2) {
        sc_usage_error("spaceyc: no input file given");
        return SC_EXIT_USAGE;
    }

    for (i = 1; (int)i < argc; ++i) {
        const char *arg = argv[i];

        if (sc_arg_is(arg, "--version")) {
            sc_out_str(SC_VERSION_TEXT "\n");
            options->version = true;
            return SC_EXIT_OK;
        }
        if (sc_arg_is(arg, "-h") || sc_arg_is(arg, "--help")) {
            sc_out_str(SC_USAGE_TEXT);
            options->version = true; /* handled; nothing further to run */
            return SC_EXIT_OK;
        }
        if (sc_arg_is(arg, "-std=spaceyc0")) {
            continue; /* accepted dialect: the wave 1 lexer profile */
        }
        if (sc_arg_is(arg, "-std=c23")) {
            sc_opt_unimplemented("-std=c23",
                "C23 semantics require wave 2+; use -std=spaceyc0");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "-std=", 5u)) {
            sc_usage_error("spaceyc: unknown -std= dialect");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fsyntax-only")) {
            syntax_only = true;
            continue;
        }
        if (sc_arg_is(arg, "--stats")) {
            stats = true;
            continue;
        }
        if (sc_arg_is(arg, "-o")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -o requires a file argument");
                return SC_EXIT_USAGE;
            }
            output = argv[i + 1];
            ++i;
            continue;
        }
        if (sc_arg_is(arg, "-O0")) {
            opt_level = 0u;
            continue;
        }
        if (sc_arg_is(arg, "-O") || sc_arg_is(arg, "-O1") ||
            sc_arg_is(arg, "-O2") || sc_arg_is(arg, "-O3")) {
            sc_opt_unimplemented(arg, "optimizer passes (M11+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-g0")) {
            continue; /* disabled debug info: nothing to do in wave 1 */
        }
        if (sc_arg_is(arg, "-g")) {
            sc_opt_unimplemented("-g", "debug information generation");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-E")) {
            sc_opt_unimplemented("-E", "preprocessing (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-S")) {
            sc_opt_unimplemented("-S", "assembly emission (M10)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-c")) {
            sc_opt_unimplemented("-c", "object emission via external assembler");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-I")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -I requires a path argument");
                return SC_EXIT_USAGE;
            }
            sc_opt_unimplemented("-I", "include search paths (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "-I", 2u) && arg[2] != '\0') {
            sc_opt_unimplemented("-I", "include search paths (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-D")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -D requires a macro argument");
                return SC_EXIT_USAGE;
            }
            sc_opt_unimplemented("-D", "macro definition (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "-D", 2u) && arg[2] != '\0') {
            sc_opt_unimplemented("-D", "macro definition (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-U")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -U requires a macro argument");
                return SC_EXIT_USAGE;
            }
            sc_opt_unimplemented("-U", "macro undefinition (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "-U", 2u) && arg[2] != '\0') {
            sc_opt_unimplemented("-U", "macro undefinition (preprocessor, M2)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fhosted") || sc_arg_is(arg, "-ffreestanding")) {
            sc_opt_unimplemented(arg, "execution environment selection");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fno-builtin")) {
            sc_opt_unimplemented("-fno-builtin", "builtin control");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fno-escape-analysis")) {
            sc_opt_unimplemented("-fno-escape-analysis", "escape analysis (M14+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fno-cross-block-dce")) {
            sc_opt_unimplemented("-fno-cross-block-dce", "cross-block DCE (M13+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fPIC")) {
            sc_opt_unimplemented("-fPIC", "position independent code (relocation semantics pending)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-Wall") || sc_arg_is(arg, "-Wextra") ||
            sc_arg_is(arg, "-Werror") || sc_arg_is(arg, "-Wpedantic")) {
            sc_opt_unimplemented(arg, "warning group control");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "--target=", 9u)) {
            sc_opt_unimplemented(arg, "target selection (x86-64-linux-gnu only, M10+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "--incremental")) {
            sc_opt_unimplemented("--incremental", "incremental compilation (M6+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "--no-incremental")) {
            sc_opt_unimplemented("--no-incremental", "incremental compilation control (M6+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "--cache-dir=", 12u)) {
            sc_opt_unimplemented("--cache-dir", "incremental cache directory (M6+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-")) {
            sc_usage_error("spaceyc: standard input input is not supported");
            return SC_EXIT_USAGE;
        }
        if (arg[0] == '-') {
            sc_usage_error("spaceyc: unknown option");
            sc_out_str(arg);
            sc_out_str("\n");
            return SC_EXIT_USAGE;
        }
        if (input != NULL) {
            sc_usage_error("spaceyc: multiple input files given");
            return SC_EXIT_USAGE;
        }
        input = arg;
    }

    if (input == NULL) {
        sc_usage_error("spaceyc: no input file given");
        return SC_EXIT_USAGE;
    }
    if (!syntax_only) {
        sc_usage_error(
            "spaceyc: only -fsyntax-only is implemented in wave 1; "
            "other output modes are diagnosed as unimplemented");
        return SC_EXIT_USAGE;
    }
    if (output != NULL) {
        sc_cli_error_literal(
            "spaceyc: -o output file is unused with -fsyntax-only");
        return SC_EXIT_USAGE;
    }

    options->input_path.data = input;
    options->input_path.length = sc_cstr_len(input);
    if (output != NULL) {
        options->output_path.data = output;
        options->output_path.length = sc_cstr_len(output);
    }
    options->optimization_level = opt_level;
    options->preprocess_only = false;
    options->syntax_only = true;
    options->emit_assembly = false;
    options->stats = stats;
    options->version = false;
    return SC_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* -fsyntax-only driver (the wave 1 smoke path)                       */
/* ------------------------------------------------------------------ */

static SC_ExitCode sc_run_syntax_only(const SC_Options *options)
{
    SC_SourceManager *mgr;
    SC_Bytes contents;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Token token;
    uint32_t file_id = 0u;
    SC_Status status;

    mgr = sc_source_create();
    if (mgr == NULL) {
        sc_cli_error_literal("spaceyc: source manager allocation failed");
        return SC_EXIT_RESOURCE_ERROR;
    }

    status = sc_source_register(mgr, options->input_path, &file_id);
    if (status != SC_OK) {
        sc_cli_error_literal(
            "spaceyc: cannot open input file (register failed)");
        sc_source_destroy(mgr);
        return SC_EXIT_COMPILE_ERROR;
    }

    status = sc_source_map(mgr, file_id, &contents);
    if (status != SC_OK) {
        sc_cli_error_literal("spaceyc: cannot map input file");
        sc_source_destroy(mgr);
        return SC_EXIT_COMPILE_ERROR;
    }

    lexer_input.file_id = file_id;
    lexer_input.input = &contents;
    lexer = sc_lexer_create(&lexer_input);
    if (lexer == NULL) {
        sc_cli_error_literal("spaceyc: lexer allocation failed");
        sc_source_unmap(mgr, file_id);
        sc_source_destroy(mgr);
        return SC_EXIT_RESOURCE_ERROR;
    }

    /* Token loop: consumes to EOF; lexical errors stream diagnostics. */
    do {
        status = sc_lexer_next(lexer, &token);
        if (status != SC_OK) {
            break;
        }
    } while (token.kind != SC_TOKEN_EOF);

    if (options->stats) {
        sc_out_str("spaceyC statistics\n\n");
        sc_out_str("source bytes:               ");
        sc_out_u64((uint64_t)contents.length);
        sc_out_str("\n");
        sc_out_str("tokens consumed:          ");
        sc_out_u64((uint64_t)sc_lexer_token_count(lexer));
        sc_out_str("\n");
        sc_out_str("symbol count:             0 (parser not yet implemented)\n");
        sc_out_str("type count:               0 (parser not yet implemented)\n");
        sc_out_str("function count:           0 (parser not yet implemented)\n");
        sc_out_str("arena bytes used:         0 (wave 1 lexer uses no arena)\n");
        sc_out_str("arena bytes reserved:     0 (wave 1 lexer uses no arena)\n");
        sc_out_str("arena peak used:          0 (wave 1 lexer uses no arena)\n");
        sc_out_str("arena bytes reused:       0 (wave 1 lexer uses no arena)\n");
        sc_out_str("optimizer fields:         not applicable in wave 1\n");
    }

    {
        SC_ExitCode result = SC_EXIT_OK;

        if (status != SC_OK || sc_lexer_error_count(lexer) != 0u) {
            result = SC_EXIT_COMPILE_ERROR;
        }
        sc_lexer_destroy(lexer);
        sc_source_unmap(mgr, file_id);
        sc_source_destroy(mgr);
        return result;
    }
}

SC_ExitCode sc_compile(const SC_Options *options)
{
    if (options == NULL) {
        return SC_EXIT_USAGE;
    }
    if (options->version) {
        return SC_EXIT_OK; /* already printed by the parser */
    }
    if (options->syntax_only) {
        return sc_run_syntax_only(options);
    }
    /* Parser rejects every other mode; reaching here is a usage bug. */
    sc_cli_error_literal("spaceyc: internal: no implemented mode selected");
    return SC_EXIT_USAGE;
}
