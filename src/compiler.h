#ifndef SPACEYC_COMPILER_H
#define SPACEYC_COMPILER_H

#include "scstd/base.h"

/*
 * Compilation options (design section 10). Wave 1 implements the
 * infrastructure; unimplemented language and optimization options
 * are rejected with an explicit diagnostic, never silently ignored.
 */
typedef struct {
    SC_String input_path;
    SC_String output_path;
    uint8_t optimization_level; /* 0..3 */
    bool preprocess_only;       /* -E */
    bool syntax_only;           /* -fsyntax-only */
    bool emit_assembly;         /* -S */
    bool stats;                 /* --stats */
    bool version;              /* --version */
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
