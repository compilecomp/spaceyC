#ifndef TESTING_COMPILER_ADAPTER_INTERNAL_H
#define TESTING_COMPILER_ADAPTER_INTERNAL_H

#include "testing/include/compiler.h"

/*
 * Test-facing adapter internals (wave 4, task W4-R).
 *
 * The frozen public compiler.h exposes only the environment-resolving
 * constructors (CTEST_CC / CTEST_GCC / CTEST_CLANG). Self tests must
 * also drive a deterministic executable spelling WITHOUT touching the
 * process environment: platform.h has getenv but no setenv (by
 * design), so the bogus-path test route is a create-with-override
 * entry point. This small header is that bridge; the integrator and
 * tests/unit/adapter_test.c include it. Not part of testing/include.
 *
 * The generic mechanism behind it is adapter_create_with_exe in
 * compiler_internal.h (any kind, any spelling); this declaration
 * names the candidate-specific spelling used by the self tests:
 * ct_candidate_create_at(path) constructs a candidate adapter whose
 * executable is exactly `path` (used verbatim, no environment
 * lookup), runs the same bounded --version availability probe, and
 * therefore reports available = false with the spawn errno reason
 * for a missing path.
 */
Compiler *ct_candidate_create_at(const char *path);

#endif
