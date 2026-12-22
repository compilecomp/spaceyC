#ifndef SPACEYC_COMPILER_H
#define SPACEYC_COMPILER_H

#include "scstd/base.h"

/*
 * Compilation options (design section 10). Wave 1 implemented
 * -fsyntax-only over the lexer; wave 2 adds preprocessing (-E,
 * -I, -D, -U) and routes -fsyntax-only through the preprocessor.
 * Unimplemented language and optimization options are rejected with
 * an explicit diagnostic, never silently ignored.
 */

/* CLI bounds: fixed capacities with loud usage errors when exceeded.
 * They bound command-line surface only; no translation-unit state is
 * limited by them. */
#define SC_MAX_INCLUDE_PATHS 64u
#define SC_MAX_CLI_MACROS 64u

typedef struct {
    SC_String input_path;
    SC_String output_path;
    SC_String include_paths[SC_MAX_INCLUDE_PATHS]; /* borrowed argv
                                                       bytes, -I order */
    size_t include_path_count;
    SC_String cli_defines[SC_MAX_CLI_MACROS]; /* raw NAME or NAME=VALUE,
                                                 borrowed argv bytes */
    size_t cli_define_count;
    SC_String cli_undefs[SC_MAX_CLI_MACROS];  /* raw NAME, borrowed */
    size_t cli_undef_count;
    uint8_t optimization_level; /* 0..3 */
    bool preprocess_only;       /* -E */
    bool syntax_only;           /* -fsyntax-only */
    bool emit_assembly;         /* -S */
    bool stats;                 /* --stats */
    /* Set for --version AND -h/--help: the argument parser prints
     * the text itself and nothing further runs (sc_compile returns
     * SC_EXIT_OK immediately for this flag). */
    bool version;
} SC_Options;

typedef enum {
    SC_EXIT_OK = 0,
    SC_EXIT_USAGE = 1,
    SC_EXIT_COMPILE_ERROR = 2,
    SC_EXIT_RESOURCE_ERROR = 3
} SC_ExitCode;

SC_ExitCode sc_compile(const SC_Options *options);
SC_ExitCode sc_parse_arguments(int argc, char **argv, SC_Options *options);

#endif
