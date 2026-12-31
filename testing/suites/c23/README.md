# C23 curated corpus

Manifests and sources for the current milestone surface. Verified
against `build/spaceyc -fsyntax-only` (all cases) and cross-checked
against GCC 14.2 `-std=c23 -pedantic-errors`.

Negative cases are of two documented kinds:

1. Invalid C23: BOTH spaceyc and GCC reject (duplicate specifiers,
   missing type specifier, register at file scope, a function
   returning an array, an array of functions, static_assert(0), a
   conflicting redeclaration, a macro redefined with a different
   body, ## at the end of a replacement list, a qualified lone void
   parameter, an enum forward reference, `void char`).

2. spaceyc0 profile rejections (tagged profile-rejection): valid C23
   that the current milestone diagnoses as unsupported by design
   (design section 1.4: recognized and diagnosed, never
   approximated). GCC accepts these; spaceyc must reject each with
   its milestone message: initializers, constant-expression
   (non-literal) array bounds, and `long double` (M5 and design
   1.3), function definitions (M6), variadic prototypes (ABI),
   constexpr (later).

Positive cases pass BOTH compilers. Differential preprocessing
tests (differential = true) compare candidate -E against GCC -E
through the token-stream normalizer.

Deferred: compile_run and runtime tests need code generation (M6+).
Imported suites (csmith, yarpgen, stdtests, ...) are deferred to a
later wave and will live under testing/suites/imported/ with an
import.properties provenance file per the architecture standard.
