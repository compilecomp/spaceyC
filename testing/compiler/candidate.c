/*
 * testing/compiler/candidate.c — the spaceyC candidate adapter.
 *
 * Resolution: CTEST_CC overrides, otherwise "build/spaceyc", used
 * verbatim. A relative spelling resolves against the harness working
 * directory at exec time (execv semantics): the harness therefore
 * runs from the repository root, exactly like the Makefile targets.
 *
 * Driven modes (compiler.h contract, verified against
 * src/compiler.c sc_parse_arguments): preprocess_only maps to -E
 * (with -o when an output path is given), everything else is
 * -fsyntax-only. The candidate receives no -std/-O/-Werror flags
 * (flags.h documents why); extras (-I/-D/-U) pass through.
 */

#include "testing/compiler/adapter_internal.h"
#include "testing/compiler/compiler_internal.h"
#include "testing/compiler/flags.h"

static CompileResult candidate_compile(Compiler *self,
                                       const CompileRequest *request)
{
    return adapter_compile_driver(self, request);
}

static CompilerInfo candidate_get_info(Compiler *self)
{
    return adapter_get_info_driver(self);
}

static void candidate_destroy(Compiler *self)
{
    adapter_destroy_driver(self);
}

static const CompilerOps candidate_ops = {
    candidate_compile,
    candidate_get_info,
    candidate_destroy,
};

Compiler *compiler_candidate_create(void)
{
    return adapter_create(&candidate_ops, COMPILER_CANDIDATE, "candidate",
                          "CTEST_CC", "build/spaceyc");
}

/*
 * Test/diagnostic constructor (adapter_internal.h): resolve nothing
 * from the environment, probe exactly `path`. A bogus spelling
 * deterministically yields available = false with the spawn errno as
 * the reason, so the self tests never mutate process state.
 */
Compiler *ct_candidate_create_at(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }
    return adapter_create_with_exe(&candidate_ops, COMPILER_CANDIDATE,
                                   "candidate", path);
}
