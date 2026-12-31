/*
 * testing/compiler/clang.c — the Clang reference adapter.
 *
 * Resolution: CTEST_CLANG overrides, otherwise "clang" (PATH lookup
 * by execv). The normalized flag set mirrors gcc.c: -std=<mode>,
 * -O<level>, -fno-diagnostics-color, -Werror on request, and the
 * same mode tail (-E/-o, -c -o, or -fsyntax-only alone). On hosts
 * without clang the version probe reports available = false with the
 * spawn errno and the runner skips the configuration with that
 * reason (never silently).
 */

#include "testing/compiler/compiler_internal.h"
#include "testing/compiler/flags.h"

static CompileResult clang_compile(Compiler *self,
                                   const CompileRequest *request)
{
    return adapter_compile_driver(self, request);
}

static CompilerInfo clang_get_info(Compiler *self)
{
    return adapter_get_info_driver(self);
}

static void clang_destroy(Compiler *self)
{
    adapter_destroy_driver(self);
}

static const CompilerOps clang_ops = {
    clang_compile,
    clang_get_info,
    clang_destroy,
};

Compiler *compiler_clang_create(void)
{
    return adapter_create(&clang_ops, COMPILER_CLANG, "clang",
                          "CTEST_CLANG", "clang");
}
