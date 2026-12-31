/*
 * testing/compiler/gcc.c — the GCC reference adapter.
 *
 * Resolution: CTEST_GCC overrides, otherwise "gcc" (PATH lookup by
 * execv). Normalized flags: -std=<mode> (request, default c23),
 * -O<level>, -fno-diagnostics-color for deterministic capture,
 * -Werror only when requested. Mode tail: -E (+ -o) for
 * preprocess_only, -c -o for object output, otherwise
 * -fsyntax-only ALONE (gcc rejects -fsyntax-only combined with -o).
 */

#include "testing/compiler/compiler_internal.h"
#include "testing/compiler/flags.h"

static CompileResult gcc_compile(Compiler *self,
                                 const CompileRequest *request)
{
    return adapter_compile_driver(self, request);
}

static CompilerInfo gcc_get_info(Compiler *self)
{
    return adapter_get_info_driver(self);
}

static void gcc_destroy(Compiler *self)
{
    adapter_destroy_driver(self);
}

static const CompilerOps gcc_ops = {
    gcc_compile,
    gcc_get_info,
    gcc_destroy,
};

Compiler *compiler_gcc_create(void)
{
    return adapter_create(&gcc_ops, COMPILER_GCC, "gcc", "CTEST_GCC",
                          "gcc");
}
