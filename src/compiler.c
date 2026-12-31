/*
 * spaceyC compilation driver (design sections 10.1 to 10.3, 4.9).
 *
 * Wave 2 implements two working modes, both routed through the M2
 * preprocessor:
 *
 *   -fsyntax-only  registers and maps the input in the process-wide
 *                   source manager, preprocesses to EOF surfacing
 *                   diagnostics, and reports counts under --stats. No
 *                   output file.
 *   -E             preprocesses only and writes the preprocessed
 *                   token text (spelling per token, newline before
 *                   every BOL token except the first, one trailing
 *                   newline). With -o FILE the text is written to a
 *                   temporary file in the destination directory and
 *                   published by rename only after every write and
 *                   the close succeeded (design section 4.9
 *                   transactional output); any failure unlinks the
 *                   temporary file and leaves a pre-existing output
 *                   untouched. Without -o the text streams to
 *                   STDOUT_FILENO.
 *
 * Every other design section 10.1 option that is not implemented in
 * wave 2 is rejected with a precise "unimplemented" diagnostic;
 * nothing is silently ignored (design section 0.2). Language
 * semantics (parser and beyond) are wave 3+, so -std=c23 stays
 * diagnosed as unimplemented.
 *
 * Exit-code mapping (SC_ExitCode): usage errors and unimplemented
 * options exit SC_EXIT_USAGE; preprocessor or engine diagnostics
 * (sc_pp_error_count / sc_diag_error_count) exit
 * SC_EXIT_COMPILE_ERROR; resource failures (allocation, sticky
 * preprocessor statuses, output-file I/O) exit SC_EXIT_RESOURCE_ERROR.
 *
 * No stdio, no malloc, no VLAs. Output goes through write(2) with
 * direct u64-to-decimal formatters (design section 4.9 forbids
 * buffered stdio in the compiler core).
 */

/*
 * readlink(2) (recovering the temporary output's name through
 * /proc/self/fd, the mechanism tests/scstd/file_test.c established)
 * needs POSIX.1-2008 visibility that -std=c2x strict mode hides.
 * scstd/file_posix.c uses the same feature-macro pattern.
 */
#define _POSIX_C_SOURCE 200809L

#include "compiler.h"

#include "scstd/diagnostic.h"
#include "scstd/file.h"
#include "scstd/string.h"
#include "preprocessor.h"
#include "parser.h"
#include "type.h"
#include "symbol.h"
#include "source.h"
#include "token.h"

#include <errno.h>
#include <stddef.h>
#include <unistd.h> /* write(2), readlink(2) */

/*
 * Local strlen/strcmp replacements: scstd/string.h works on SC_String
 * slices; the CLI needs a few null-terminated argv comparisons and
 * cannot pull in <string.h> hidden-buffering concerns (audit forbids
 * stdio only; plain string.h is allowed, but direct implementations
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
#define SC_VERSION_TEXT "spaceyC version 0.2.0 (spaceyc0 subset, wave 2: M2 preprocessor)"
/*
 * The one canonical usage line: SC_USAGE_TEXT starts with it and the
 * usage-error helper prints it, both from this single definition, so
 * the two can never drift apart (review R5-F11).
 */
#define SC_USAGE_LINE "usage: " SC_PROGNAME " [options] INPUT\n"
#define SC_USAGE_TEXT \
    SC_USAGE_LINE \
    "       " SC_PROGNAME " -E [-std=spaceyc0] [-I PATH] [-D NAME[=VALUE]] [-U NAME] [-o FILE] INPUT\n" \
    "       " SC_PROGNAME " --version | -h | --help\n" \
    "implemented in wave 2: -std=spaceyc0, -E, -fsyntax-only, -I PATH, -D NAME[=VALUE],\n" \
    "-U NAME, -o FILE (with -E), -O0, -g0, --stats (with -fsyntax-only), --version, -h/--help\n" \
    "all other design section 10.1 options are diagnosed as unimplemented\n"

/* ------------------------------------------------------------------ */
/* write(2) output helpers (no printf family)                          */
/* ------------------------------------------------------------------ */

/*
 * One bounded write loop for one descriptor: partial writes and
 * EINTR are handled, zero-progress write failures are reported.
 * The -E stdout sink checks the result; usage/version/stats callers
 * have no way to report a stdout failure and ignore it.
 */
static bool sc_write_all(int fd, const void *data, size_t size)
{
    const unsigned char *cursor = (const unsigned char *)data;

    while (size > 0u) {
        ssize_t written = write(fd, cursor, size);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (written == 0) {
            return false;
        }
        cursor += (size_t)written;
        size -= (size_t)written;
    }
    return true;
}

static void sc_out_str(const char *text)
{
    (void)sc_write_all(STDOUT_FILENO, text, sc_cstr_len(text));
}

/* Decimal digits of value into dst (at most 20); returns the count. */
static size_t sc_u64_to_decimal(uint64_t value, char *dst)
{
    char tmp[20]; /* max uint64_t is 20 decimal digits */
    size_t count = 0u;
    size_t i;

    do {
        tmp[count] = (char)('0' + (value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u);

    for (i = 0u; i < count; ++i) {
        dst[i] = tmp[count - 1u - i];
    }
    return count;
}

static void sc_out_u64(uint64_t value)
{
    char digits[20]; /* max uint64_t is 20 decimal digits */

    (void)sc_write_all(STDOUT_FILENO, digits, sc_u64_to_decimal(value, digits));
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

/*
 * Appends length bytes into buf while they fit before the NUL slot;
 * false when the bound cut the text short. Every bounded message
 * builder below funnels through this one primitive.
 */
static bool sc_cli_buf_write(char *buf, size_t *used, size_t capacity,
                             const char *text, size_t length)
{
    size_t i = 0u;

    while (i < length) {
        if (*used + 1u >= capacity) {
            return false;
        }
        buf[*used] = text[i];
        ++*used;
        ++i;
    }
    return true;
}

/* sc_cli_buf_write for NUL-terminated text. */
static bool sc_cli_buf_append(char *buf, size_t *used, size_t capacity,
                              const char *text)
{
    return sc_cli_buf_write(buf, used, capacity, text, sc_cstr_len(text));
}

/*
 * One "option OPT: WHAT is not implemented in wave 2" diagnostic;
 * what is always a noun phrase so the fixed tail reads
 * grammatically. The complete message is checked against the
 * 192-byte buffer BEFORE the fixed tail is written: a message the
 * buffer would cut ends with a literal "..." marker instead, so a
 * truncation is always visible (review R5-F9).
 */
static void sc_opt_unimplemented(const char *option, const char *what)
{
    static const char head[] = "option ";
    static const char mid[] = ": ";
    static const char tail[] = " is not implemented in wave 2";
    static const char marker[] = "...";
    char buf[192];
    size_t used = 0u;
    size_t capacity;
    bool truncated;

    truncated = sc_cstr_len(option) + sc_cstr_len(what) +
                    (sizeof(head) - 1u) + (sizeof(mid) - 1u) +
                    (sizeof(tail) - 1u) + 1u >
                sizeof(buf);
    /* Truncated messages reserve the marker's three bytes, so the
     * "..." always fits and the line never ends mid-word silently. */
    capacity = truncated ? sizeof(buf) - (sizeof(marker) - 1u)
                         : sizeof(buf);

    (void)sc_cli_buf_append(buf, &used, capacity, head);
    (void)sc_cli_buf_append(buf, &used, capacity, option);
    (void)sc_cli_buf_append(buf, &used, capacity, mid);
    (void)sc_cli_buf_append(buf, &used, capacity, what);
    (void)sc_cli_buf_append(buf, &used, capacity, tail);
    if (truncated) {
        buf[used] = '.';
        ++used;
        buf[used] = '.';
        ++used;
        buf[used] = '.';
        ++used;
    }
    buf[used] = '\0';

    sc_cli_error_literal(buf);
}

static void sc_usage_error(const char *message)
{
    sc_cli_error_literal(message);
    sc_out_str(SC_USAGE_LINE);
}

/*
 * CLI capacity usage error: "spaceyc: too many <what> (limit is N)".
 * The number is formatted from the compiler.h macro bound through
 * the u64 writer, so the printed text and the enforced limit cannot
 * drift apart (review R5-F22).
 */
static void sc_cli_limit_error(const char *what, uint64_t limit)
{
    char buf[96];
    char digits[21]; /* 20 digits + NUL slot */
    size_t used = 0u;
    size_t digit_count;

    buf[0] = '\0';
    if (sc_cli_buf_append(buf, &used, sizeof(buf), "spaceyc: too many ") &&
        sc_cli_buf_append(buf, &used, sizeof(buf), what) &&
        sc_cli_buf_append(buf, &used, sizeof(buf), " (limit is ")) {
        digit_count = sc_u64_to_decimal(limit, digits);
        digits[digit_count] = '\0';
        if (sc_cli_buf_append(buf, &used, sizeof(buf), digits)) {
            (void)sc_cli_buf_append(buf, &used, sizeof(buf), ")");
        }
    }
    sc_usage_error(buf);
}

/*
 * Appends one raw macro text (NAME or NAME=VALUE for -D, NAME for
 * -U) into its fixed CLI table in command-line order. Returns false
 * when the table is full; the caller turns that into a loud usage
 * error (the CLI bound is a command-line surface limit only, never a
 * translation-unit limit).
 */
static bool sc_cli_store_macro(SC_String *table, size_t *count, const char *raw)
{
    if (*count >= SC_MAX_CLI_MACROS) {
        return false;
    }
    table[*count].data = raw;
    table[*count].length = sc_cstr_len(raw);
    ++*count;
    return true;
}

SC_ExitCode sc_parse_arguments(int argc, char **argv, SC_Options *options)
{
    const char *input = NULL;
    const char *output = NULL;
    bool syntax_only = false;
    bool preprocess_only = false;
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
            continue; /* accepted dialect: the wave 1/2 lexer profile */
        }
        if (sc_arg_is(arg, "-std=c23")) {
            sc_opt_unimplemented("-std=c23",
                "C23 language semantics (use -std=spaceyc0)");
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
        if (sc_arg_is(arg, "-E")) {
            preprocess_only = true;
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
            if (argv[i + 1][0] == '\0') {
                sc_usage_error("spaceyc: -o requires a nonempty file argument");
                return SC_EXIT_USAGE;
            }
            if (output != NULL) {
                sc_usage_error("spaceyc: multiple '-o' arguments");
                return SC_EXIT_USAGE;
            }
            output = argv[i + 1];
            ++i;
            continue;
        }
        /* -I PATH and -IPATH: include search path, in -I order. */
        if (sc_arg_is(arg, "-I")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -I requires a path argument");
                return SC_EXIT_USAGE;
            }
            if (options->include_path_count >= SC_MAX_INCLUDE_PATHS) {
                sc_cli_limit_error("-I paths",
                                  (uint64_t)SC_MAX_INCLUDE_PATHS);
                return SC_EXIT_USAGE;
            }
            options->include_paths[options->include_path_count].data =
                argv[i + 1];
            options->include_paths[options->include_path_count].length =
                sc_cstr_len(argv[i + 1]);
            ++options->include_path_count;
            ++i;
            continue;
        }
        if (sc_arg_starts(arg, "-I", 2u) && arg[2] != '\0') {
            if (options->include_path_count >= SC_MAX_INCLUDE_PATHS) {
                sc_cli_limit_error("-I paths",
                                  (uint64_t)SC_MAX_INCLUDE_PATHS);
                return SC_EXIT_USAGE;
            }
            options->include_paths[options->include_path_count].data =
                arg + 2;
            options->include_paths[options->include_path_count].length =
                sc_cstr_len(arg + 2);
            ++options->include_path_count;
            continue;
        }
        /* -D NAME, -DNAME, -D NAME=VALUE, -DNAME=VALUE. The raw
         * slice is stored verbatim; sc_setup_preprocessor splits it
         * at the first '=' per the sc_pp_define_cli contract. */
        if (sc_arg_is(arg, "-D")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -D requires a macro argument");
                return SC_EXIT_USAGE;
            }
            if (argv[i + 1][0] == '\0' || argv[i + 1][0] == '=') {
                sc_usage_error("spaceyc: -D requires a macro name");
                return SC_EXIT_USAGE;
            }
            if (!sc_cli_store_macro(options->cli_defines,
                                    &options->cli_define_count,
                                    argv[i + 1])) {
                sc_cli_limit_error("-D options", (uint64_t)SC_MAX_CLI_MACROS);
                return SC_EXIT_USAGE;
            }
            ++i;
            continue;
        }
        if (sc_arg_starts(arg, "-D", 2u) && arg[2] != '\0') {
            if (arg[2] == '=') {
                sc_usage_error("spaceyc: -D requires a macro name");
                return SC_EXIT_USAGE;
            }
            if (!sc_cli_store_macro(options->cli_defines,
                                    &options->cli_define_count,
                                    arg + 2)) {
                sc_cli_limit_error("-D options", (uint64_t)SC_MAX_CLI_MACROS);
                return SC_EXIT_USAGE;
            }
            continue;
        }
        /* -U NAME and -UNAME. The driver rejects the two shapes that
         * carry no macro name at all (empty and '='-leading); the
         * preprocessor's CLI application owns identifier validation
         * (review R5-F6). */
        if (sc_arg_is(arg, "-U")) {
            if ((int)i + 1 >= argc || argv[i + 1] == NULL) {
                sc_usage_error("spaceyc: -U requires a macro argument");
                return SC_EXIT_USAGE;
            }
            if (argv[i + 1][0] == '\0' || argv[i + 1][0] == '=') {
                sc_usage_error("spaceyc: -U requires a macro name");
                return SC_EXIT_USAGE;
            }
            if (!sc_cli_store_macro(options->cli_undefs,
                                    &options->cli_undef_count,
                                    argv[i + 1])) {
                sc_cli_limit_error("-U options", (uint64_t)SC_MAX_CLI_MACROS);
                return SC_EXIT_USAGE;
            }
            ++i;
            continue;
        }
        if (sc_arg_starts(arg, "-U", 2u) && arg[2] != '\0') {
            if (arg[2] == '=') {
                sc_usage_error("spaceyc: -U requires a macro name");
                return SC_EXIT_USAGE;
            }
            if (!sc_cli_store_macro(options->cli_undefs,
                                    &options->cli_undef_count,
                                    arg + 2)) {
                sc_cli_limit_error("-U options", (uint64_t)SC_MAX_CLI_MACROS);
                return SC_EXIT_USAGE;
            }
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
            continue; /* disabled debug info: nothing to do in wave 2 */
        }
        if (sc_arg_is(arg, "-g")) {
            sc_opt_unimplemented("-g", "debug information generation");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-gline-tables-only")) {
            sc_opt_unimplemented("-gline-tables-only",
                "line-table debug information");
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
        if (sc_arg_is(arg, "-fhosted") || sc_arg_is(arg, "-ffreestanding")) {
            sc_opt_unimplemented(arg, "execution environment selection");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fno-builtin")) {
            sc_opt_unimplemented("-fno-builtin", "builtin control");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-fno-semantic-interposition")) {
            sc_opt_unimplemented("-fno-semantic-interposition",
                "symbol preemption control");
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
        if (sc_arg_is(arg, "-pedantic")) {
            sc_opt_unimplemented("-pedantic", "strict ISO diagnostic mode");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "--target=", 9u)) {
            sc_opt_unimplemented(arg, "target selection (x86-64-linux-gnu only, M10+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "--incremental")) {
            sc_opt_unimplemented("--incremental", "incremental compilation (M10.1+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "--no-incremental")) {
            sc_opt_unimplemented("--no-incremental", "incremental compilation control (M10.1+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_starts(arg, "--cache-dir=", 12u)) {
            sc_opt_unimplemented("--cache-dir", "incremental cache directory (M10.1+)");
            return SC_EXIT_USAGE;
        }
        if (sc_arg_is(arg, "-")) {
            sc_usage_error(
                "spaceyc: reading from standard input ('-') is not supported");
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
    if (syntax_only && preprocess_only) {
        sc_usage_error("spaceyc: -E and -fsyntax-only are mutually exclusive");
        return SC_EXIT_USAGE;
    }
    if (!syntax_only && !preprocess_only) {
        sc_usage_error(
            "spaceyc: no output mode given: only -E and -fsyntax-only "
            "are implemented in wave 2");
        return SC_EXIT_USAGE;
    }
    if (preprocess_only && stats) {
        sc_usage_error(
            "spaceyc: --stats is not implemented with -E in wave 2 "
            "(the -E token stream must stay clean)");
        return SC_EXIT_USAGE;
    }
    if (syntax_only && output != NULL) {
        sc_usage_error(
            "spaceyc: -o output file is unused with -fsyntax-only");
        return SC_EXIT_USAGE;
    }

    options->input_path.data = input;
    options->input_path.length = sc_cstr_len(input);
    if (output != NULL) {
        /*
         * INVARIANT (the license for the sc_file_rename_cstr commit
         * in sc_finish_temp_output): the -o operand slice always
         * aliases ONE WHOLE argv element -- the parser stores
         * argv[i + 1] verbatim above and accepts no joined "-oFILE"
         * spelling -- and main's contract NUL-terminates every argv
         * element. output_path.data is therefore already a C string
         * whose strlen equals the sc_cstr_len stored below, so the
         * -E publication path can pass it to rename(2) with zero
         * copy and no path window (scstd/file.h rename_cstr
         * contract; ACS 16.1: the SC_String rename form would
         * rebuild the name into one of two 4096-byte buffers to
         * recover what argv already provides).
         */
        options->output_path.data = output;
        options->output_path.length = sc_cstr_len(output);
    }
    options->optimization_level = opt_level;
    options->preprocess_only = preprocess_only;
    options->syntax_only = syntax_only;
    options->emit_assembly = false;
    options->stats = stats;
    options->version = false;
    return SC_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Shared preprocessor pipeline setup (both modes)                     */
/* ------------------------------------------------------------------ */

/*
 * Splits one raw -D slice at the FIRST '=' into the (name,
 * replacement) pair the preprocessor contract defines
 * (src/preprocessor.h, sc_pp_define_cli): NAME with no '=' defines
 * to the literal "1"; NAME= passes an empty replacement; NAME=VALUE
 * passes the VALUE bytes. The name is never empty here (the argument
 * parser rejected -D with an empty or '='-leading text).
 */
static void sc_cli_split_define(SC_String raw, SC_String *name,
                                SC_String *replacement)
{
    size_t i = 0u;

    while (i < raw.length && raw.data[i] != '=') {
        ++i;
    }
    name->data = raw.data;
    name->length = i;
    if (i < raw.length) {
        replacement->length = raw.length - i - 1u;
        replacement->data = (replacement->length > 0u)
                                ? (raw.data + i + 1u)
                                : "";
    } else {
        replacement->data = "1";
        replacement->length = 1u;
    }
}

/*
 * Directory part of an output path for sc_file_open_temp: everything
 * up to (not including) the last '/'; "." when the path has no
 * slash. The temporary file is created in the destination directory
 * so publication is a same-filesystem rename (design section 4.9).
 */
static SC_String sc_output_directory(SC_String path)
{
    size_t i = path.length;

    while (i > 0u && path.data[i - 1u] != '/') {
        --i;
    }
    if (i == 0u) {
        SC_String dot;

        dot.data = ".";
        dot.length = 1u;
        return dot;
    }
    return sc_str_slice(path, 0u, i);
}

/* Stack bound for the recovered temporary path; matches the scstd
 * file layer's 4096-byte path scratch. */
#define SC_TEMP_PATH_MAX 4096u

/* Recognizable prefix for spaceyC-owned temporary output files
 * (design section 4.9: crash leftovers must be identifiable). */
#define SC_TEMP_PREFIX "spaceyc_tmp_"

/*
 * Recovers the path of the open temporary output file through
 * /proc/self/fd (the mechanism tests/scstd/file_test.c established).
 * sc_file_open_temp does not return the generated name, and
 * reconstructing "<dir>/<prefix>.<pid>.<attempt>" would be ambiguous
 * when a crashed leftover forced a later attempt: the kernel's link
 * target is authoritative. readlink does not NUL-terminate, so only
 * the length is stored; the -E publication caller NUL-terminates at
 * [length] itself, which is in bounds because the truncation rule
 * below guarantees link_len < capacity (review board W3C3-R4 F2).
 * False on any readlink failure or when the name would not fit
 * without truncation (link_len == capacity is indistinguishable
 * from truncation).
 */
static bool sc_recover_temp_path(const SC_File *file, char *buffer,
                                 size_t capacity, size_t *length)
{
    static const char proc_prefix[] = "/proc/self/fd/";
    char link_path[sizeof(proc_prefix) + 10u]; /* int: at most 10 digits */
    char digits[10];
    size_t used = 0u;
    size_t digit_count = 0u;
    size_t i;
    unsigned int value;
    ssize_t link_len;

    if (file == NULL || !file->valid || file->fd < 0) {
        return false;
    }

    value = (unsigned int)file->fd; /* fd checked nonnegative above */
    do {
        digits[digit_count] = (char)('0' + (value % 10u));
        ++digit_count;
        value /= 10u;
    } while (value != 0u && digit_count < sizeof(digits));

    for (i = 0u; i + 1u < sizeof(proc_prefix) && used < sizeof(link_path);
         ++i) {
        link_path[used] = proc_prefix[i];
        ++used;
    }
    while (digit_count != 0u && used < sizeof(link_path)) {
        --digit_count;
        link_path[used] = digits[digit_count];
        ++used;
    }
    if (used + 1u > sizeof(link_path)) {
        return false;
    }
    link_path[used] = '\0';

    link_len = readlink(link_path, buffer, capacity);
    if (link_len <= 0 || (size_t)link_len >= capacity) {
        return false;
    }
    *length = (size_t)link_len;
    return true;
}

/*
 * Candidate bound for sc_unlink_temp_candidates: sc_file_open_temp
 * tries at most SC_FILE_TEMP_ATTEMPTS (64, scstd/file_posix.c)
 * candidates; the loop below must cover every candidate of this
 * process. Unlinking a name that does not exist is a no-op, so the
 * bound being an upper bound is harmless; it only must never be a
 * lower bound.
 */
#define SC_TEMP_CANDIDATE_ATTEMPTS 64u

/*
 * Last-resort temp cleanup when the authoritative /proc/self/fd name
 * could not be recovered (review R5-F15; design section 4.9): the
 * candidate names embed this process's pid and the recognizable
 * prefix, so unlinking every candidate of THIS pid removes only
 * files this compilation created (the winning attempt is unknown;
 * crashed leftovers of the same pid are exactly the recognizable
 * crash-leftover case the design wants cleaned). Called BEFORE the
 * descriptor is closed, so only a genuine crash may leave a temp
 * file behind.
 */
/*
 * Caller-owned workspace (ACS 34.2/34.8; review board W3C3-R4 F3):
 * the candidate paths are built in the caller's window instead of
 * a second 4096 byte frame. Both call sites pass the finalization
 * helper's temp_path window, whose contents are dead exactly when
 * this runs (the recovery failed, so the recovered name was never
 * read). The workspace contents are invalid after the call returns.
 */
static void sc_unlink_temp_candidates(SC_String directory, char *workspace,
                                      size_t capacity)
{
    static const char slash[] = "/";
    static const char dot[] = ".";
    char digits[21]; /* 20 digits + NUL slot */
    size_t used = 0u;
    size_t after_pid;
    size_t pid_len;
    uint64_t pid;
    uint32_t attempt;

    if (directory.data == NULL || directory.length == 0u ||
        workspace == NULL || capacity == 0u) {
        return;
    }
    if (!sc_cli_buf_write(workspace, &used, capacity, directory.data,
                         directory.length) ||
        !sc_cli_buf_append(workspace, &used, capacity, slash) ||
        !sc_cli_buf_append(workspace, &used, capacity, SC_TEMP_PREFIX) ||
        !sc_cli_buf_append(workspace, &used, capacity, dot)) {
        return; /* the open itself could not have fit either */
    }
    pid = (uint64_t)getpid();
    pid_len = sc_u64_to_decimal(pid, digits);
    if (!sc_cli_buf_write(workspace, &used, capacity, digits, pid_len) ||
        !sc_cli_buf_append(workspace, &used, capacity, dot)) {
        return;
    }
    after_pid = used;
    for (attempt = 0u; attempt < SC_TEMP_CANDIDATE_ATTEMPTS; ++attempt) {
        size_t len = after_pid;
        size_t attempt_len = sc_u64_to_decimal((uint64_t)attempt, digits);

        if (!sc_cli_buf_write(workspace, &len, capacity, digits,
                              attempt_len)) {
            break; /* longer than the workspace: cannot exist */
        }
        {
            SC_String candidate = {workspace, len};

            (void)sc_file_unlink(candidate);
        }
    }
}

/*
 * One bounded write to the -E output sink: the temporary file when
 * file is non-NULL, else STDOUT_FILENO. Both underlying loops handle
 * short writes and EINTR; false means the write failed and the sink
 * is abandoned. Per-token direct writes are deliberate: write-all
 * already handles partial transfers, and a buffering layer would be
 * unmeasured work (correctness first; design section 4.9).
 */
static bool sc_emit_write(SC_File *file, const void *data, size_t size)
{
    if (size == 0u) {
        return true;
    }
    if (file != NULL) {
        return sc_file_write(file, data, size, NULL) == SC_OK;
    }
    return sc_write_all(STDOUT_FILENO, data, size);
}

/*
 * Shared pipeline setup for both modes: registers and maps the input
 * file in the process-wide source manager, creates the preprocessor
 * over the mapping, and applies -I paths, -D definitions, and -U
 * undefinitions in command-line order before the first pull.
 *
 * *mapping must stay live in the driver until after sc_pp_destroy:
 * the preprocessor borrows it (src/preprocessor.h contract). On any
 * failure every acquired resource is released here and the precise
 * exit code is returned; the out parameters stay NULL then.
 */
static SC_ExitCode sc_setup_preprocessor(const SC_Options *options,
                                         SC_SourceManager **mgr_out,
                                         uint32_t *file_id_out,
                                         SC_Bytes *mapping_out,
                                         SC_Preprocessor **pp_out)
{
    SC_SourceManager *mgr;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    uint32_t file_id = 0u;
    size_t i;

    *mgr_out = NULL;
    *pp_out = NULL;
    *file_id_out = 0u;

    mgr = sc_source_create();
    if (mgr == NULL) {
        sc_cli_error_literal("spaceyc: source manager allocation failed");
        return SC_EXIT_RESOURCE_ERROR;
    }

    if (sc_source_register(mgr, options->input_path, &file_id) != SC_OK) {
        sc_cli_error_literal(
            "spaceyc: cannot open input file (register failed)");
        sc_source_destroy(mgr);
        return SC_EXIT_COMPILE_ERROR;
    }

    if (sc_source_map(mgr, file_id, mapping_out) != SC_OK) {
        sc_cli_error_literal("spaceyc: cannot map input file");
        sc_source_destroy(mgr);
        return SC_EXIT_COMPILE_ERROR;
    }

    input.file_id = file_id;
    input.path = options->input_path; /* borrowed argv; process lifetime */
    input.input = mapping_out;        /* driver-owned mapping view */
    pp = sc_pp_create(&input);
    if (pp == NULL) {
        sc_cli_error_literal("spaceyc: preprocessor allocation failed");
        sc_source_unmap(mgr, file_id);
        sc_source_destroy(mgr);
        return SC_EXIT_RESOURCE_ERROR;
    }

    for (i = 0u; i < options->include_path_count; ++i) {
        if (sc_pp_add_include_path(pp, options->include_paths[i]) != SC_OK) {
            sc_cli_error_literal(
                "spaceyc: cannot configure include search path");
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_RESOURCE_ERROR;
        }
    }

    for (i = 0u; i < options->cli_define_count; ++i) {
        SC_String name;
        SC_String replacement;
        SC_Status status;

        sc_cli_split_define(options->cli_defines[i], &name, &replacement);
        status = sc_pp_define_cli(pp, name, replacement);
        if (status != SC_OK) {
            if (status == SC_OUT_OF_MEMORY || status == SC_LIMIT_EXCEEDED) {
                sc_cli_error_literal(
                    "spaceyc: preprocessor resource failure while defining CLI macro");
                sc_pp_destroy(pp);
                sc_source_unmap(mgr, file_id);
                sc_source_destroy(mgr);
                return SC_EXIT_RESOURCE_ERROR;
            }
            sc_cli_error_literal(
                "spaceyc: cannot apply command-line macro definition");
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_COMPILE_ERROR;
        }
    }

    for (i = 0u; i < options->cli_undef_count; ++i) {
        SC_Status status = sc_pp_undef_cli(pp, options->cli_undefs[i]);

        if (status != SC_OK) {
            if (status == SC_OUT_OF_MEMORY || status == SC_LIMIT_EXCEEDED) {
                sc_cli_error_literal(
                    "spaceyc: preprocessor resource failure while undefining CLI macro");
                sc_pp_destroy(pp);
                sc_source_unmap(mgr, file_id);
                sc_source_destroy(mgr);
                return SC_EXIT_RESOURCE_ERROR;
            }
            sc_cli_error_literal(
                "spaceyc: cannot apply command-line macro undefinition");
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_COMPILE_ERROR;
        }
    }

    *mgr_out = mgr;
    *file_id_out = file_id;
    *pp_out = pp;
    return SC_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* -fsyntax-only driver: preprocess to EOF, diagnostics only          */
/* ------------------------------------------------------------------ */

static SC_ExitCode sc_run_syntax_only(const SC_Options *options)
{
    SC_SourceManager *mgr;
    SC_Preprocessor *pp;
    SC_Bytes contents;
    uint32_t file_id;
    uint32_t decl_count = 0u;
    uint32_t rejected_count = 0u;
    uint32_t symbol_count = 0u;
    uint32_t type_count = 0u;
    SC_Status status = SC_OK;
    SC_ExitCode result = SC_EXIT_OK;
    SC_ExitCode setup;

    contents.data = NULL;
    contents.length = 0u;
    setup = sc_setup_preprocessor(options, &mgr, &file_id, &contents, &pp);
    if (setup != SC_EXIT_OK) {
        return setup;
    }

    /* M4: the token stream feeds the declaration parser (design
     * section 2.3; src/parser.h). The parser consumes to EOF, binds
     * symbols and types in the M3 tables, and emits its own
     * diagnostics through the global sink. The interner is owned by
     * the preprocessor; the type and symbol singletons are created
     * here and destroyed in reverse order. */
    {
        SC_TypeTable *types = sc_type_table_create();
        SC_SymbolTable *symbols = sc_symbol_table_create();
        SC_Parser *parser;

        if (types == NULL || symbols == NULL) {
            sc_cli_error_literal("spaceyc: semantic table allocation failed");
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_RESOURCE_ERROR;
        }
        parser = sc_parser_create(pp, types, symbols);
        if (parser == NULL) {
            sc_cli_error_literal("spaceyc: parser allocation failed");
            sc_type_table_destroy(types);
            sc_symbol_table_destroy(symbols);
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_RESOURCE_ERROR;
        }
        status = sc_parser_run(parser);
        decl_count = sc_parser_decl_count(parser);
        rejected_count = sc_parser_rejected_count(parser);
        symbol_count = (uint32_t)sc_symbol_count(symbols);
        type_count = (uint32_t)sc_type_table_count(types);
        sc_parser_destroy(parser);
        sc_type_table_destroy(types);
        sc_symbol_table_destroy(symbols);
    }

    if (options->stats) {
        size_t arena_used = 0u;
        size_t arena_reserved = 0u;
        size_t arena_peak = 0u;
        size_t arena_trimmed = 0u;
        bool have_pp = pp != NULL;

        /* Design 10.3 arena fields, scoped truthfully: the numbers
         * cover the preprocessor module's own arenas only
         * (sc_pp_arena_stats, preprocessor.h); scstd arenas do not
         * track reuse, so that field says so instead of printing a
         * false number. No later stage reports yet. */
        if (have_pp) {
            sc_pp_arena_stats(pp, &arena_used, &arena_reserved,
                              &arena_peak, &arena_trimmed);
        }
        (void)arena_trimmed; /* no design 10.3 field consumes
                               * trimming yet */

        sc_out_str("spaceyC statistics\n\n");
        sc_out_str("input file bytes:                    ");
        sc_out_u64((uint64_t)contents.length);
        sc_out_str("\n");
        sc_out_str("tokens consumed:                     ");
        sc_out_u64((uint64_t)sc_pp_token_count(pp));
        sc_out_str("\n");
        sc_out_str("preprocessor errors:                 ");
        sc_out_u64((uint64_t)sc_pp_error_count(pp));
        sc_out_str("\n");
        sc_out_str("declarations completed:               ");
        sc_out_u64((uint64_t)decl_count);
        sc_out_str("\n");
        sc_out_str("declarations rejected (unsupported): ");
        sc_out_u64((uint64_t)rejected_count);
        sc_out_str("\n");
        sc_out_str("symbols bound:                       ");
        sc_out_u64((uint64_t)symbol_count);
        sc_out_str("\n");
        sc_out_str("types interned:                       ");
        sc_out_u64((uint64_t)type_count);
        sc_out_str("\n");
        if (have_pp) {
            sc_out_str("arena bytes used (preprocessor):     ");
            sc_out_u64((uint64_t)arena_used);
            sc_out_str("\n");
            sc_out_str("arena bytes reserved (preprocessor): ");
            sc_out_u64((uint64_t)arena_reserved);
            sc_out_str("\n");
            sc_out_str("arena peak used (preprocessor):      ");
            sc_out_u64((uint64_t)arena_peak);
            sc_out_str("\n");
        } else {
            sc_out_str("arena bytes used (preprocessor):     not available\n");
            sc_out_str("arena bytes reserved (preprocessor): not available\n");
            sc_out_str("arena peak used (preprocessor):      not available\n");
        }
        sc_out_str("arena bytes reused:                  "
                   "not tracked by scstd arenas (wave 3+)\n");
        sc_out_str("optimizer fields:                    "
                   "not applicable (optimizer not yet implemented)\n");
    }

    if (status == SC_OUT_OF_MEMORY) {
        /* sc_parser_run returns SC_OUT_OF_MEMORY only for resource
         * failures; SC_ERROR means diagnosed syntax or conformance
         * errors and falls through to the compile-error gate. */
        result = SC_EXIT_RESOURCE_ERROR;
    } else if (sc_pp_error_count(pp) != 0u || sc_diag_error_count() != 0u) {
        /* Engine-level errors flow through the global diagnostic
         * sink, so both counters gate success (scstd/diagnostic.h). */
        result = SC_EXIT_COMPILE_ERROR;
    }

    sc_pp_destroy(pp);
    sc_source_unmap(mgr, file_id);
    sc_source_destroy(mgr);
    return result;
}

/* ------------------------------------------------------------------ */
/* -E driver: preprocess only, emit preprocessed token text           */
/* ------------------------------------------------------------------ */

/*
 * Finalizes the -E temporary output: the entire former tail of
 * sc_run_preprocess_only, extracted so that the 4096-byte
 * temp_path window exists only while finalization runs.
 *
 * WHY the extraction (wave-2 stack audit): sc_run_preprocess_only
 * measured 4.22 KiB, dominated by temp_path, and the publication
 * rename stacked sc_file_rename's two 4096-byte conversion windows
 * (8.05 KiB frame) on top of the drain. Finalization runs AFTER
 * the token drain has finished, so the peak drain stack carries
 * neither frame (ACS 21.3 stack frame reduction; 34.3 lifetime
 * schedule: temp_path's first use is the readlink below, its last
 * use is the rename or unlink, and no pointer into it outlives
 * this call). ACS 16.2 forbids making the buffer static merely to
 * avoid stack consumption, so it stays automatic, scoped to this
 * function -- the smallest region that needs it.
 *
 * temp is the open temporary output file (the sole caller invokes
 * this only with a file sink). result is the drain verdict:
 * SC_EXIT_OK attempts publication (recover name, flush+close,
 * rename); any other code never publishes and only removes the
 * temporary. The return value is the final exit code: publication
 * failures downgrade result to SC_EXIT_RESOURCE_ERROR exactly like
 * the former inlined block; a failing result is returned unchanged
 * and never upgraded.
 */
static SC_ExitCode sc_finish_temp_output(SC_File *temp,
                                         const SC_Options *options,
                                         SC_ExitCode result)
{
    char temp_path[SC_TEMP_PATH_MAX];
    size_t temp_path_len = 0u;
    bool temp_path_known;

    /*
     * One recovery shared by both branches below; the former block
     * recovered once per branch, and readlink changes no state, so
     * hoisting the call is behavior-identical.
     */
    temp_path_known = sc_recover_temp_path(temp, temp_path,
                                           sizeof(temp_path),
                                           &temp_path_len);
    if (temp_path_known) {
        /*
         * readlink(2) does not NUL-terminate, and
         * sc_recover_temp_path's truncation rule guarantees
         * link_len < capacity, so this write stays inside the
         * buffer. The C-string view is what the zero-copy rename
         * below consumes; the length-bounded SC_String unlinks
         * never read the terminator.
         */
        temp_path[temp_path_len] = '\0';
    }

    if (result == SC_EXIT_OK) {
        /* Publication path (design section 4.9): recover the temp
         * name, check the close result, then rename; any failure
         * unlinks the temporary and leaves a pre-existing output
         * file untouched. */
        if (!temp_path_known) {
            sc_cli_error_literal(
                "spaceyc: cannot resolve temporary output file path");
            /* Remove this process's own candidates BEFORE closing:
             * only a genuine crash may leave a temp file (design
             * section 4.9, review R5-F15). The temp_path window is
             * dead (recovery failed), so the candidate builder
             * reuses it as its workspace (ACS 34.2). */
            sc_unlink_temp_candidates(
                sc_output_directory(options->output_path), temp_path,
                sizeof(temp_path));
            sc_file_close(temp);
            return SC_EXIT_RESOURCE_ERROR;
        }

        {
            SC_String from = {temp_path, temp_path_len};

            if (sc_file_flush_close(temp) != SC_OK) {
                sc_cli_error_literal(
                    "spaceyc: cannot finalize temporary output file");
                (void)sc_file_unlink(from);
                return SC_EXIT_RESOURCE_ERROR;
            }
            /*
             * Zero-copy publication: both operands are already
             * NUL-terminated C strings -- temp_path was terminated
             * above, and options->output_path.data aliases ONE
             * WHOLE argv element (invariant documented at its
             * assignment in sc_parse_arguments; main's contract
             * NUL-terminates argv). No path window exists on this
             * path (sc_file_rename_cstr, scstd/file.h), where the
             * SC_String rename form materializes two 4096-byte
             * buffers (ACS 16.1).
             */
            if (sc_file_rename_cstr(
                    temp_path, options->output_path.data) != SC_OK) {
                sc_cli_error_literal(
                    "spaceyc: cannot publish output file");
                (void)sc_file_unlink(from);
                return SC_EXIT_RESOURCE_ERROR;
            }
        }
        return result; /* SC_EXIT_OK here: published */
    }

    /* Failure: never publish. Best-effort temp removal: the
     * recovered name when readlink cooperates, otherwise this
     * process's own candidate names (design section 4.9, review
     * R5-F15). */
    if (temp_path_known) {
        SC_String from = {temp_path, temp_path_len};

        sc_file_close(temp);
        (void)sc_file_unlink(from);
    } else {
        /* Recovery failed: the temp_path window is dead, so the
         * candidate builder reuses it as its workspace (ACS 34.2). */
        sc_unlink_temp_candidates(
            sc_output_directory(options->output_path), temp_path,
            sizeof(temp_path));
        sc_file_close(temp);
    }
    return result;
}

static SC_ExitCode sc_run_preprocess_only(const SC_Options *options)
{
    SC_SourceManager *mgr;
    SC_Preprocessor *pp;
    SC_Bytes contents;
    uint32_t file_id;
    SC_Token token;
    SC_File temp;
    SC_File *sink_file; /* NULL: stdout sink */
    bool first_token = true;
    bool io_failed = false;
    bool resource_failed = false;
    bool engine_failed = false;
    SC_Status status;
    SC_ExitCode result;
    SC_ExitCode setup;

    contents.data = NULL;
    contents.length = 0u;
    temp.fd = -1;
    temp.valid = false;
    sink_file = NULL;

    setup = sc_setup_preprocessor(options, &mgr, &file_id, &contents, &pp);
    if (setup != SC_EXIT_OK) {
        return setup;
    }

    if (options->output_path.length != 0u) {
        SC_String directory = sc_output_directory(options->output_path);
        SC_String prefix = {SC_TEMP_PREFIX, sizeof(SC_TEMP_PREFIX) - 1u};

        if (sc_file_open_temp(&temp, directory, prefix) != SC_OK) {
            sc_cli_error_literal(
                "spaceyc: cannot create temporary output file in target directory");
            sc_pp_destroy(pp);
            sc_source_unmap(mgr, file_id);
            sc_source_destroy(mgr);
            return SC_EXIT_RESOURCE_ERROR;
        }
        sink_file = &temp;
    }

    /*
     * Token loop (the -E wire format): a newline before every BOL
     * token except the first; tokens on one line are separated by a
     * single space. The separator is deferred: the space after a
     * token is written only when the NEXT token continues the line,
     * so lines carry no trailing space and EOF gets only the final
     * newline. Errors already streamed through the sink; the loop
     * still drains to EOF so the counts are final. Engine-diagnosed
     * error tokens arrive with SC_OK and are ordinary tokens (frozen
     * pp contract): their diagnostic already streamed, a
     * synthetic-origin error token has no spellable bytes, so
     * nothing is emitted for it and the drain continues.
     */
    for (;;) {
        SC_String spelling;

        status = sc_pp_next(pp, &token);
        if (status != SC_OK) {
            resource_failed = true;
            break;
        }
        if (token.kind == (uint16_t)SC_TOKEN_EOF) {
            break;
        }
        if (sc_pp_spelling(pp, &token, &spelling) != SC_OK) {
            if (token.kind == (uint16_t)SC_TOKEN_ERROR) {
                /* Synthetic-origin error token: unspellable by design;
                 * the diagnostic already streamed. Keep draining to
                 * EOF (nothing was emitted, so the separator state is
                 * unaffected). */
                continue;
            }
            /* Classification probe (review board W3C3-R3 F4): a
             * spelling failure for a non ERROR token is either the
             * preprocessor's sticky resource latch (a desplice
             * scratch exhaustion surfaces here first, as the
             * documented {NULL, 0} unresolvable view) or a genuine
             * internal inconsistency. One follow-up pull observes
             * the latch: sc_pp_next checks the sticky fatal at entry
             * and returns it, so a latched resource failure is
             * classified SC_EXIT_RESOURCE_ERROR, not misreported as
             * an internal compile error. The probe result is
             * otherwise discarded; the drain ends here in both
             * cases. */
            {
                SC_Token probe;
                if (sc_pp_next(pp, &probe) != SC_OK) {
                    resource_failed = true;
                    break;
                }
            }
            sc_cli_error_literal(
                "spaceyc: internal: cannot resolve token spelling for -E output");
            engine_failed = true;
            break;
        }
        if (!first_token) {
            bool line_break = (token.flags & SC_TOKEN_FLAG_BOL) != 0u;
            if (!sc_emit_write(sink_file, line_break ? "\n" : " ",
                               1u)) {
                io_failed = true;
                break;
            }
        }
        if (!sc_emit_write(sink_file, spelling.data, spelling.length)) {
            io_failed = true;
            break;
        }
        first_token = false;
    }
    if (!io_failed && !resource_failed && !engine_failed) {
        if (!sc_emit_write(sink_file, "\n", 1u)) {
            io_failed = true;
        }
    }

    if (resource_failed) {
        result = SC_EXIT_RESOURCE_ERROR;
    } else if (io_failed) {
        result = SC_EXIT_RESOURCE_ERROR;
    } else if (engine_failed || sc_pp_error_count(pp) != 0u ||
               sc_diag_error_count() != 0u) {
        result = SC_EXIT_COMPILE_ERROR;
    } else {
        result = SC_EXIT_OK;
    }

    /*
     * Temp-output finalization runs only after the drain above has
     * finished, so the 4096-byte temp-path window it owns is dead
     * for the whole token loop: the peak drain stack no longer
     * carries it (window and drain never coexist; ACS 21.3 stack
     * frame reduction, 34.3 lifetime schedule). ACS 16.2 forbids
     * making that buffer static merely to avoid stack consumption;
     * sc_finish_temp_output keeps it automatic inside the smallest
     * region that needs it.
     */
    if (sink_file != NULL) {
        result = sc_finish_temp_output(sink_file, options, result);
    }

    sc_pp_destroy(pp);
    sc_source_unmap(mgr, file_id);
    sc_source_destroy(mgr);
    return result;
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
    if (options->preprocess_only) {
        return sc_run_preprocess_only(options);
    }
    /* Parser rejects every other mode; reaching here is a usage bug. */
    sc_cli_error_literal("spaceyc: internal: no implemented mode selected");
    return SC_EXIT_USAGE;
}
