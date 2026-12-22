/*
 * spaceyC CLI entry point (design section 10.1). Thin: parse
 * arguments, run the compilation driver, map the result to the
 * process exit code. All policy lives in compiler.c.
 */

#include "compiler.h"

int main(int argc, char **argv)
{
    SC_Options options;
    SC_ExitCode status;

    /*
     * sc_parse_arguments fills the options record and performs every
     * usage diagnostic itself, including --version/--help handling,
     * so this function contains no option knowledge at all.
     */
    status = sc_parse_arguments(argc, argv, &options);
    if (status != SC_EXIT_OK) {
        return (int)status;
    }

    status = sc_compile(&options);
    return (int)status;
}
