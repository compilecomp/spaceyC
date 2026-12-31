#ifndef TESTING_COMPILER_FLAGS_H
#define TESTING_COMPILER_FLAGS_H

#include <stddef.h>

#include "testing/execution/capture.h"
#include "testing/include/compiler.h"

/*
 * Shared flag-vector construction (architecture section 5: adapters
 * translate a normalized request into an argument vector, never a
 * shell string). Every string and the argv array itself live in the
 * caller's capture owner arena; nothing is executed here.
 *
 * Candidate policy (verified against src/compiler.c
 * sc_parse_arguments, the wave 2/3 CLI surface):
 *   - preprocess_only maps to "-E" (plus "-o <path>" when an output
 *     path is given);
 *   - otherwise "-fsyntax-only";
 *   - output_path is IGNORED in syntax mode: the candidate still runs
 *     -fsyntax-only (the mode survives; only the -o destination is
 *     dropped, because object emission is an M6+ milestone;
 *     compiler.h documents the runner-level skip reason, so the
 *     adapter never silently changes meaning);
 *   - NO -std flag is passed: "-std=c23" is a usage error today (only
 *     the wave-1/2 dialect "-std=spaceyc0" is accepted, and it names a
 *     different language profile, so passing it would lie about the
 *     requested mode);
 *   - NO -O flag is passed: only "-O0" is accepted and it is a no-op;
 *     "-O1/-O2/-O3" are usage errors;
 *   - NO -Werror: warning-group control is a usage error today;
 *   - extras (-I/-D/-U) are passed through in request order.
 *
 * GCC/Clang policy: "-std=<mode>" (request standard_mode, default
 * "c23"), "-O<level>", "-fno-diagnostics-color" (deterministic
 * capture), "-Werror" only when requested, extras, then the mode
 * tail: preprocess_only -> "-E" (+ "-o"); output_path -> "-c -o";
 * otherwise "-fsyntax-only" ALONE (gcc/clang reject -fsyntax-only
 * combined with -o).
 */

typedef enum {
    FLAGS_CANDIDATE = 0,
    FLAGS_GCC,
    FLAGS_CLANG
} FlagProfile;

typedef struct {
    char **argv;    /* arena owned; NULL terminated */
    size_t argc;
} FlagVector;

/* Builds the complete argv for one profile and request. */
void flags_build(FlagVector *vector, CaptureOwner *owner,
                 FlagProfile profile, const char *executable,
                 const CompileRequest *request);

/*
 * Renders argv newline separated into buffer (the metadata record and
 * the self-test view). Writes at most capacity bytes (NUL terminated
 * whenever capacity >= 1) and returns the full needed length
 * including the terminator.
 */
size_t flags_render(const FlagVector *vector, char *buffer,
                    size_t capacity);

#endif
