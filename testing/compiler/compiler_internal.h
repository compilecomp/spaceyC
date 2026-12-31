#ifndef TESTING_COMPILER_COMPILER_INTERNAL_H
#define TESTING_COMPILER_COMPILER_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#include "testing/compiler/flags.h"
#include "testing/execution/capture.h"
#include "testing/include/compiler.h"

/*
 * Adapter internals shared by compiler.c, candidate.c, gcc.c, and
 * clang.c. Not part of the frozen public compiler.h.
 *
 * Adapter state lives in one anonymous platform page per Compiler
 * instance (platform_internal_map; no libc heap under testing/):
 * fixed-size exe/version/reason fields. Availability is decided once
 * at construction by a version probe spawn (see compiler.c), so the
 * ops vtable and the runner see a stable record.
 */

typedef struct AdapterImpl AdapterImpl;

struct AdapterImpl {
    CompilerKind kind;
    char name[32];
    char executable[4096];      /* resolved spelling (env override or
                                   default; used verbatim, so relative
                                   defaults resolve against the
                                   harness working directory) */
    bool available;
    char unavailable_reason[256];
    char version[256];          /* first line of --version */
};

/*
 * Shared driver (compiler.c): constructs the adapter state, runs the
 * version probe, and implements the common compile path (flags_build
 * + process_spawn + per-call arena copy of the outputs through the
 * capture ownership protocol, freed by compiler_result_destroy).
 * The ops argument is the frozen public CompilerOps vtable of the
 * adapter file.
 */
Compiler *adapter_create(const CompilerOps *ops, CompilerKind kind,
                         const char *name, const char *env_var,
                         const char *default_exe);

/*
 * Test/diagnostic constructor: resolves nothing from the environment
 * and probes exactly the given executable spelling. Used by the
 * adapter self tests (a missing path must deterministically produce
 * available = false with a reason).
 */
Compiler *adapter_create_with_exe(const CompilerOps *ops,
                                  CompilerKind kind, const char *name,
                                  const char *executable);

/* Common ops implementations (compiler.c). */
CompileResult adapter_compile_driver(Compiler *self,
                                     const CompileRequest *request);
CompilerInfo adapter_get_info_driver(Compiler *self);
void adapter_destroy_driver(Compiler *self);

/* Flag profile for an adapter kind. */
FlagProfile adapter_flag_profile(CompilerKind kind);

#endif
