/*
 * testing/fuzz/custom23.c — structured C23 generator (PRIMARY)
 * (c23-compiler-testing-architecture.md section 12; wave 4, task
 * W4-T2).
 *
 * SCOPE DECISION (recorded here per the task resolution): every file
 * this generator emits is VALID C23 that the current candidate
 * (spaceyc0, wave 4: M2 preprocessor + M4 declarations) must accept
 * at BOTH -E and -fsyntax-only, and whose -E token stream must equal
 * GCC's under the differential normalizer. The originally requested
 * ~10 percent deliberately-invalid population is NOT generated:
 * invalid declarations still pass gcc -E (rejection happens at
 * compile), so a fuzz manifest marked differential=true would flag a
 * legitimate candidate diagnostic as a mismatch and bury real signal.
 * The diagnosed-rejection coverage (missing semicolon, duplicate
 * specifiers, zero array bound, initializers, function definitions,
 * variadic prototypes, constexpr, ...) lives in the CURATED corpus
 * under testing/suites/c23/declarations/ instead, where each case
 * states its expectation explicitly. custom23 still detects frontend
 * crashes, hangs, and -E/-fsyntax-only divergences from GCC — that is
 * its job.
 *
 * TEMPLATE LIST (weighted; every template is self-contained valid
 * C23; sections concatenate because all declared names are unique):
 *
 *  preprocessing (10)
 *   1 object_macro_array   #define M <lit> + array bound use
 *   2 paste_stringize      function-like macro with raw # and ## and
 *                          a stringize use in static_assert
 *   3 undef_redefine       #define V 4 / use / #undef / redefine / use
 *                          (pins the wave 4 fix)
 *   4 if_arith             #if division truncation, %, unsigned
 *                          shifts with counts 0..63, dead #else
 *   5 ifdef_chain          #ifdef / #elif defined() / #else / #endif
 *   6 line_directive       #line N "vx_gen.c" + declaration
 *   7 null_directive       lone '#'
 *   8 spliced_directive    #def\<newline>ine NAME <lit>
 *   9 spliced_literal      static_assert message with a
 *                          backslash-newline splice inside the string
 *  10 macro_decl           macro expanding to a full declaration
 *
 *  declarations (10)
 *  11 scalars              scalar objects over the builtin battery
 *  12 typedef_use          typedef of a builtin + object + pointer
 *  13 pointer_quals        pointer chains with const/volatile/
 *                          restrict (restrict only on pointers)
 *  14 array_literal_bounds arrays with decimal / hex / binary /
 *                          digit-separated literal bounds
 *  15 prototypes           named and unnamed parameter lists
 *  16 function_pointer     function pointer declarator
 *  17 fnptr_array          array of function pointers
 *  18 tags                 struct and union TAG declarations (no
 *                          bodies; enum tags are a documented M8
 *                          profile rejection and stay out)
 *  19 static_asserts       static_assert with integer/character
 *                          literal conditions, with and without
 *                          message
 *  20 storage              extern and static declarations
 *
 *  stress (3)
 *  21 nested_parens        up to 64 nested grouping parentheses in
 *                          one declarator
 *  22 comma_list           comma-separated declarator lists
 *  23 long_identifiers     identifiers up to 120 bytes
 *
 * DELIBERATELY NEVER EMITTED: #error (aborts by design), initializers
 * (M5 profile rejection), enum tags (M8), function bodies (M6),
 * variadic prototypes (M6), non-literal array bounds (M5), sizeof
 * (M5), aggregates with member lists (M6). Comments and string
 * literals never contain parentheses or braces, so a byte-level
 * balance counter over the file is exact (the self test relies on
 * it).
 *
 * DETERMINISM: the whole output stream derives from the seed through
 * generator_mix64 (splitmix64 finalizer; see generator.c). The rng
 * state starts at mix64(seed) and every draw is
 * mix64(state ^ golden-gamma), a pure function chain — same seed,
 * byte-identical file, no host state involved.
 *
 * No heap, no stdio: output is built in an SC_Buffer over a
 * per-generate arena and written with platform_write_file. No OS
 * headers; <string.h> is not included (-Iscstd shadows it), byte
 * helpers are local.
 */

#include "testing/include/generator.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t c23_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool c23_puts(SC_Buffer *out, const char *text)
{
    return sc_buffer_append(out, text, c23_cstr_len(text)) == SC_OK;
}

static bool c23_put_byte(SC_Buffer *out, char byte)
{
    return sc_buffer_append_byte(out, (uint8_t)byte) == SC_OK;
}

/* Appends text + one newline. */
static bool c23_putln(SC_Buffer *out, const char *text)
{
    return c23_puts(out, text) && c23_put_byte(out, '\n');
}

static bool c23_put_u64(SC_Buffer *out, uint64_t value)
{
    char tmp[20];
    size_t digits = 0u;

    do {
        tmp[digits++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (digits != 0u) {
        if (!c23_put_byte(out, tmp[--digits])) {
            return false;
        }
    }
    return true;
}

static size_t c23_u64_digits(uint64_t value)
{
    size_t digits = 1u;

    while (value >= 10u) {
        value /= 10u;
        ++digits;
    }
    return digits;
}

/* Renders decimal into buffer (cap includes the terminator slot);
 * returns the digit count, 0 when it does not fit. */
static size_t c23_render_u64(uint64_t value, char *buffer, size_t cap)
{
    size_t digits = c23_u64_digits(value);
    size_t i;

    if (digits >= cap) {
        return 0u;
    }
    for (i = 0u; i < digits; ++i) {
        buffer[digits - 1u - i] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    buffer[digits] = '\0';
    return digits;
}

static bool c23_put_hex(SC_Buffer *out, uint64_t value)
{
    static const char hexd[] = "0123456789abcdef";
    char tmp[16];
    size_t used = 0u;

    do {
        tmp[used++] = hexd[value & 0xfu];
        value >>= 4;
    } while (value != 0u && used < sizeof(tmp));
    if (!c23_puts(out, "0x")) {
        return false;
    }
    while (used != 0u) {
        if (!c23_put_byte(out, tmp[--used])) {
            return false;
        }
    }
    return true;
}

static bool c23_put_binary(SC_Buffer *out, uint32_t value)
{
    char tmp[32];
    size_t used = 0u;

    do {
        tmp[used++] = (value & 1u) != 0u ? '1' : '0';
        value >>= 1;
    } while (value != 0u && used < sizeof(tmp));
    while (used < 6u) { /* fixed width keeps the form recognizable */
        tmp[used++] = '0';
    }
    if (!c23_puts(out, "0b")) {
        return false;
    }
    while (used != 0u) {
        if (!c23_put_byte(out, tmp[--used])) {
            return false;
        }
    }
    return true;
}

/* Decimal with C23 digit separators (groups of 2 digits); the
 * constant has the same value as plain decimal. */
static bool c23_put_decimal_separated(SC_Buffer *out, uint64_t value)
{
    char tmp[20];
    size_t digits = 0u;
    size_t i;

    do {
        tmp[digits++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    for (i = 0u; i < digits; ++i) {
        /* separator between 2-digit groups, never leading/trailing */
        if (i != 0u && (digits - i) % 2u == 0u) {
            if (!c23_put_byte(out, '\'')) {
                return false;
            }
        }
        if (!c23_put_byte(out, tmp[digits - 1u - i])) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Seeded stream (generator_mix64 only)                                */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t state;
} C23Rng;

static void c23_rng_init(C23Rng *rng, uint64_t seed)
{
    rng->state = generator_mix64(seed);
}

static uint64_t c23_rng_next(C23Rng *rng)
{
    /* mix64(0) == 0 is a fixed point; xor with the golden gamma first
     * so even a zero state steps. Every emitted draw passes through
     * generator_mix64 (the documented determinism kernel). */
    rng->state = generator_mix64(rng->state ^ 0x9e3779b97f4a7c15ULL);
    return rng->state;
}

/* Uniform draw below `bound` (bound >= 1) without modulo bias:
 * rejection sampling over the largest aligned multiple. */
static uint64_t c23_below(C23Rng *rng, uint64_t bound)
{
    uint64_t limit;
    uint64_t draw;

    if (bound <= 1u) {
        return 0u;
    }
    limit = UINT64_MAX - (UINT64_MAX % bound);
    for (;;) {
        draw = c23_rng_next(rng);
        if (draw < limit) {
            return draw % bound;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Naming (unique by construction; never a keyword)                    */
/* ------------------------------------------------------------------ */

/*
 * Every identifier is "vx" + 0..4 letters from [a-h] + "_" + a
 * monotonically increasing decimal counter. No C23 keyword starts
 * with "vx", and the counter makes conflicting redeclaration (which
 * would be an invalid file) impossible. Names are rendered into the
 * caller's buffer so templates can reuse the exact spelling (macro
 * definition and use sites, typedef and object sites).
 */
typedef struct {
    uint64_t counter;
} C23Ctx;

static size_t c23_make_name(C23Ctx *ctx, C23Rng *rng, char *buffer,
                            size_t cap)
{
    size_t extra = (size_t)c23_below(rng, 5u);
    size_t used = 0u;
    size_t i;

    if (cap < 6u) {
        return 0u;
    }
    buffer[used++] = 'v';
    buffer[used++] = 'x';
    for (i = 0u; i < extra; ++i) {
        buffer[used++] = (char)('a' + (int)c23_below(rng, 8u));
    }
    buffer[used++] = '_';
    ctx->counter += 1u;
    used += c23_render_u64(ctx->counter, &buffer[used], cap - used);
    return used;
}

/* Long-identifier variant: same safety rules, letter run stretched. */
static size_t c23_make_long_name(C23Ctx *ctx, C23Rng *rng, char *buffer,
                                 size_t cap)
{
    size_t extra = 60u + (size_t)c23_below(rng, 60u);
    size_t used = 0u;
    size_t i;

    if (cap < extra + 8u) {
        return 0u;
    }
    buffer[used++] = 'v';
    buffer[used++] = 'x';
    for (i = 0u; i < extra; ++i) {
        buffer[used++] = (char)('a' + (int)c23_below(rng, 8u));
    }
    buffer[used++] = '_';
    ctx->counter += 1u;
    used += c23_render_u64(ctx->counter, &buffer[used], cap - used);
    return used;
}

/* Macro/typedef names share the counter (separate namespaces, but
 * uniqueness keeps sections independent). */
static size_t c23_make_macro_name(C23Ctx *ctx, C23Rng *rng,
                                  char *buffer, size_t cap)
{
    size_t used;

    if (cap < 8u) {
        return 0u;
    }
    buffer[0] = 'v';
    buffer[1] = 'x';
    buffer[2] = 'M';
    used = 3u;
    ctx->counter += 1u;
    used += c23_render_u64(ctx->counter, &buffer[used], cap - used);
    buffer[used] = (char)('a' + (int)c23_below(rng, 8u));
    used += 1u;
    buffer[used] = '\0';
    return used;
}

static bool c23_put_name(SC_Buffer *out, const char *name, size_t len)
{
    return sc_buffer_append(out, name, len) == SC_OK;
}

/* ------------------------------------------------------------------ */
/* Builtin type battery                                                */
/* ------------------------------------------------------------------ */

static const char *const c23_builtins[] = {
    "bool", "char", "signed char", "unsigned char",
    "short", "unsigned short", "int", "unsigned int",
    "long", "unsigned long", "long long", "unsigned long long",
    "float", "double"
};

/* "long double" is deliberately absent: the spaceyc0 profile
 * diagnoses it (probe-verified) while GCC accepts it, so emitting it
 * would fabricate a candidate-vs-GCC divergence that is a profile
 * fact, not a defect. It joins the corpus profile-rejection cases
 * instead. */

#define C23_BUILTIN_COUNT \
    (sizeof(c23_builtins) / sizeof(c23_builtins[0]))

static const char *c23_pick_builtin(C23Rng *rng)
{
    return c23_builtins[c23_below(rng, (uint64_t)C23_BUILTIN_COUNT)];
}

/* Name scratch windows (120-byte long identifiers fit). */
#define C23_NAME_CAP 192u

/* ------------------------------------------------------------------ */
/* Templates                                                           */
/* ------------------------------------------------------------------ */

/* 1. object macro + array bound use */
static bool tpl_object_macro_array(C23Ctx *ctx, C23Rng *r,
                                   SC_Buffer *out)
{
    char macro[C23_NAME_CAP];
    char obj[C23_NAME_CAP];
    size_t macro_len = c23_make_macro_name(ctx, r, macro,
                                           sizeof(macro));
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));
    uint64_t bound = 1u + c23_below(r, 64u);

    if (macro_len == 0u || obj_len == 0u) {
        return false;
    }
    return c23_puts(out, "#define ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_put_byte(out, ' ') && c23_put_u64(out, bound) &&
           c23_put_byte(out, '\n') && c23_puts(out, "int ") &&
           c23_put_name(out, obj, obj_len) &&
           c23_puts(out, " [ ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " ] ;\n");
}

/* 2. function-like macro with raw # and ## plus a stringize use in
 * static_assert (message contains no parentheses/braces). */
static bool tpl_paste_stringize(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char cat[C23_NAME_CAP];
    char str[C23_NAME_CAP];
    char left[C23_NAME_CAP];
    size_t cat_len = c23_make_macro_name(ctx, r, cat, sizeof(cat));
    size_t str_len = c23_make_macro_name(ctx, r, str, sizeof(str));
    size_t left_len = c23_make_name(ctx, r, left, sizeof(left));
    uint64_t value = 1u + c23_below(r, 99u);

    if (cat_len == 0u || str_len == 0u || left_len == 0u) {
        return false;
    }
    return c23_puts(out, "#define ") &&
           c23_put_name(out, cat, cat_len) &&
           c23_puts(out, "(a, b) a ## b\n#define ") &&
           c23_put_name(out, str, str_len) &&
           c23_puts(out, "(x) # x\nint ") &&
           c23_put_name(out, left, left_len) &&
           c23_puts(out, " ;\nstatic_assert ( 1 , ") &&
           c23_put_name(out, str, str_len) &&
           c23_puts(out, " ( value is ) ) ;\nint ") &&
           c23_put_name(out, cat, cat_len) &&
           c23_puts(out, " ( vx , ") &&
           c23_put_u64(out, value) &&
           c23_puts(out, " ) ;\n");
}

/* 3. #undef + re-define + use (pins the wave 4 fix) */
static bool tpl_undef_redefine(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char macro[C23_NAME_CAP];
    char first[C23_NAME_CAP];
    char second[C23_NAME_CAP];
    size_t macro_len = c23_make_macro_name(ctx, r, macro,
                                           sizeof(macro));
    size_t first_len = c23_make_name(ctx, r, first, sizeof(first));
    size_t second_len = c23_make_name(ctx, r, second, sizeof(second));

    if (macro_len == 0u || first_len == 0u || second_len == 0u) {
        return false;
    }
    return c23_puts(out, "#define ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " 4\nint ") &&
           c23_put_name(out, first, first_len) &&
           c23_puts(out, " [ ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " ] ;\n#undef ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, "\n#define ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " 17\nint ") &&
           c23_put_name(out, second, second_len) &&
           c23_puts(out, " [ ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " ] ;\n");
}

/* 4. #if arithmetic: division truncation, remainder, unsigned shifts
 * (counts 0..63), plus an always-false branch through #else. The
 * generator computes the expected results with plain uint64
 * arithmetic, so the guarded declarations are always the live ones. */
static bool tpl_if_arith(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char live1[C23_NAME_CAP];
    char live2[C23_NAME_CAP];
    char live3[C23_NAME_CAP];
    char dead[C23_NAME_CAP];
    uint64_t a = c23_below(r, 1000u);
    uint64_t b = 1u + c23_below(r, 99u);
    uint64_t v = 1u + c23_below(r, 15u);
    uint64_t k = c23_below(r, 61u); /* v << k always fits 64 bits */
    size_t l1 = c23_make_name(ctx, r, live1, sizeof(live1));
    size_t l2 = c23_make_name(ctx, r, live2, sizeof(live2));
    size_t l3 = c23_make_name(ctx, r, live3, sizeof(live3));
    size_t ld = c23_make_name(ctx, r, dead, sizeof(dead));

    if (l1 == 0u || l2 == 0u || l3 == 0u || ld == 0u) {
        return false;
    }
    if (!c23_puts(out, "#if ( ") || !c23_put_u64(out, a) ||
        !c23_puts(out, " / ") || !c23_put_u64(out, b) ||
        !c23_puts(out, " ) == ") || !c23_put_u64(out, a / b) ||
        !c23_puts(out, " && ( ") || !c23_put_u64(out, a) ||
        !c23_puts(out, " % ") || !c23_put_u64(out, b) ||
        !c23_puts(out, " ) == ") || !c23_put_u64(out, a % b) ||
        !c23_puts(out, "\nint ") ||
        !c23_put_name(out, live1, l1) ||
        !c23_puts(out, " ;\n#else\nint ") ||
        !c23_put_name(out, dead, ld) ||
        !c23_putln(out, " ;\n#endif")) {
        return false;
    }
    if (!c23_puts(out, "\n#if ( ( ( ") || !c23_put_u64(out, v) ||
        !c23_puts(out, "u ) << ") || !c23_put_u64(out, k) ||
        !c23_puts(out, " ) >> ") || !c23_put_u64(out, k) ||
        !c23_puts(out, " ) == ") || !c23_put_u64(out, v) ||
        !c23_puts(out, "u\nint ") || !c23_put_name(out, live2, l2) ||
        !c23_putln(out, " ;\n#endif")) {
        return false;
    }
    /* third form: a comparison the generator knows is true */
    return c23_puts(out, "\n#if ( ") && c23_put_u64(out, a) &&
           c23_puts(out, " + ") && c23_put_u64(out, b) &&
           c23_puts(out, " ) > ") && c23_put_u64(out, a) &&
           c23_puts(out, "\nint ") &&
           c23_put_name(out, live3, l3) &&
           c23_putln(out, " ;\n#endif");
}

/* 5. #ifdef / #elif defined() / #else / #endif chain with one live
 * branch (the defined macro is defined; the others are not). */
static bool tpl_ifdef_chain(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char defined_macro[C23_NAME_CAP];
    char never_macro[C23_NAME_CAP];
    char live[C23_NAME_CAP];
    char dead1[C23_NAME_CAP];
    char dead2[C23_NAME_CAP];
    char dead3[C23_NAME_CAP];
    size_t dm = c23_make_macro_name(ctx, r, defined_macro,
                                    sizeof(defined_macro));
    size_t nm = c23_make_macro_name(ctx, r, never_macro,
                                    sizeof(never_macro));
    size_t lv = c23_make_name(ctx, r, live, sizeof(live));
    size_t d1 = c23_make_name(ctx, r, dead1, sizeof(dead1));
    size_t d2 = c23_make_name(ctx, r, dead2, sizeof(dead2));
    size_t d3 = c23_make_name(ctx, r, dead3, sizeof(dead3));

    if (dm == 0u || nm == 0u || lv == 0u || d1 == 0u || d2 == 0u ||
        d3 == 0u) {
        return false;
    }
    return c23_puts(out, "#define ") &&
           c23_put_name(out, defined_macro, dm) &&
           c23_puts(out, " 1\n#ifdef ") &&
           c23_put_name(out, never_macro, nm) &&
           c23_puts(out, "\nint ") &&
           c23_put_name(out, dead1, d1) &&
           c23_puts(out, " ;\n#elif defined ( ") &&
           c23_put_name(out, defined_macro, dm) &&
           c23_puts(out, " )\nint ") &&
           c23_put_name(out, live, lv) &&
           c23_puts(out, " ;\n#else\nint ") &&
           c23_put_name(out, dead2, d2) &&
           c23_puts(out, " ;\n#endif\n#ifndef ") &&
           c23_put_name(out, never_macro, nm) &&
           c23_puts(out, "\nint ") &&
           c23_put_name(out, dead3, d3) &&
           c23_putln(out, " ;\n#endif");
}

/* 6. #line directive + declaration after it */
static bool tpl_line_directive(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));
    uint64_t line = 100u + c23_below(r, 9900u);

    if (obj_len == 0u) {
        return false;
    }
    return c23_puts(out, "#line ") && c23_put_u64(out, line) &&
           c23_puts(out, " \"vx_gen.c\"\nint ") &&
           c23_put_name(out, obj, obj_len) &&
           c23_putln(out, " ;");
}

/* 7. null directive */
static bool tpl_null_directive(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));

    if (obj_len == 0u) {
        return false;
    }
    return c23_putln(out, "#") && c23_puts(out, "int ") &&
           c23_put_name(out, obj, obj_len) && c23_putln(out, " ;");
}

/* 8. spliced directive name: #def\<newline>ine */
static bool tpl_spliced_directive(C23Ctx *ctx, C23Rng *r,
                                  SC_Buffer *out)
{
    char macro[C23_NAME_CAP];
    char obj[C23_NAME_CAP];
    size_t macro_len = c23_make_macro_name(ctx, r, macro,
                                           sizeof(macro));
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));
    uint64_t bound = 1u + c23_below(r, 32u);

    if (macro_len == 0u || obj_len == 0u) {
        return false;
    }
    return c23_putln(out, "#def\\") &&
           c23_puts(out, "ine ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_put_byte(out, ' ') && c23_put_u64(out, bound) &&
           c23_put_byte(out, '\n') && c23_puts(out, "int ") &&
           c23_put_name(out, obj, obj_len) &&
           c23_puts(out, " [ ") &&
           c23_put_name(out, macro, macro_len) &&
           c23_puts(out, " ] ;\n");
}

/* 9. spliced string literal inside a static_assert message */
static bool tpl_spliced_literal(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));

    if (obj_len == 0u) {
        return false;
    }
    return c23_putln(out, "static_assert ( 1 , \"ab\\") &&
           c23_puts(out, "cd\" ) ;\nint ") &&
           c23_put_name(out, obj, obj_len) && c23_putln(out, " ;");
}

/* 10. macro expanding to a full declaration */
static bool tpl_macro_decl(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char decl[C23_NAME_CAP];
    char use1[C23_NAME_CAP];
    char use2[C23_NAME_CAP];
    size_t decl_len = c23_make_macro_name(ctx, r, decl, sizeof(decl));
    size_t u1 = c23_make_name(ctx, r, use1, sizeof(use1));
    size_t u2 = c23_make_name(ctx, r, use2, sizeof(use2));

    if (decl_len == 0u || u1 == 0u || u2 == 0u) {
        return false;
    }
    return c23_puts(out, "#define ") &&
           c23_put_name(out, decl, decl_len) &&
           c23_putln(out, "( n ) int n ;") &&
           c23_put_name(out, decl, decl_len) &&
           c23_puts(out, " ( ") &&
           c23_put_name(out, use1, u1) &&
           c23_puts(out, " )\n") &&
           c23_put_name(out, decl, decl_len) &&
           c23_puts(out, " ( ") &&
           c23_put_name(out, use2, u2) &&
           c23_puts(out, " )\n");
}

/* 11. scalars over the builtin battery */
static bool tpl_scalars(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    size_t count = 1u + (size_t)c23_below(r, 3u);
    size_t i;

    for (i = 0u; i < count; ++i) {
        char obj[C23_NAME_CAP];
        size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));

        if (obj_len == 0u) {
            return false;
        }
        if (!c23_puts(out, c23_pick_builtin(r)) ||
            !c23_put_byte(out, ' ') ||
            !c23_put_name(out, obj, obj_len) ||
            !c23_putln(out, " ;")) {
            return false;
        }
    }
    return true;
}

/* 12. typedef of a builtin + object + pointer */
static bool tpl_typedef_use(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char td[C23_NAME_CAP];
    char obj[C23_NAME_CAP];
    char ptr[C23_NAME_CAP];
    size_t td_len = c23_make_name(ctx, r, td, sizeof(td));
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));
    size_t ptr_len = c23_make_name(ctx, r, ptr, sizeof(ptr));

    if (td_len == 0u || obj_len == 0u || ptr_len == 0u) {
        return false;
    }
    return c23_puts(out, "typedef ") && c23_puts(out, c23_pick_builtin(r)) &&
           c23_put_byte(out, ' ') &&
           c23_put_name(out, td, td_len) &&
           c23_putln(out, " ;") &&
           c23_put_name(out, td, td_len) &&
           c23_put_byte(out, ' ') &&
           c23_put_name(out, obj, obj_len) &&
           c23_putln(out, " ;") &&
           c23_put_name(out, td, td_len) &&
           c23_puts(out, " * ") &&
           c23_put_name(out, ptr, ptr_len) &&
           c23_putln(out, " ;");
}

/* 13. pointer chains with qualifiers (restrict only on pointers) */
static bool tpl_pointer_quals(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char plain[C23_NAME_CAP];
    char cptr[C23_NAME_CAP];
    char vptr[C23_NAME_CAP];
    char rptr[C23_NAME_CAP];
    size_t p = c23_make_name(ctx, r, plain, sizeof(plain));
    size_t c = c23_make_name(ctx, r, cptr, sizeof(cptr));
    size_t v = c23_make_name(ctx, r, vptr, sizeof(vptr));
    size_t q = c23_make_name(ctx, r, rptr, sizeof(rptr));

    if (p == 0u || c == 0u || v == 0u || q == 0u) {
        return false;
    }
    return c23_puts(out, "int * ") &&
           c23_put_name(out, plain, p) &&
           c23_putln(out, " ;") &&
           c23_putln(out, "const int * ") &&
           c23_put_name(out, cptr, c) &&
           c23_putln(out, " ;") &&
           c23_putln(out, "volatile int * ") &&
           c23_put_name(out, vptr, v) &&
           c23_putln(out, " ;") &&
           c23_putln(out, "int * restrict ") &&
           c23_put_name(out, rptr, q) &&
           c23_putln(out, " ;");
}

/* 14. arrays with literal bounds in several spellings */
static bool tpl_array_literal_bounds(C23Ctx *ctx, C23Rng *r,
                                     SC_Buffer *out)
{
    uint64_t dec = 1u + c23_below(r, 999u);
    uint64_t hexv = 1u + c23_below(r, 255u);
    uint32_t binv = 1u + (uint32_t)c23_below(r, 63u);
    uint64_t sepv = 100u + c23_below(r, 9000u);
    char a1[C23_NAME_CAP];
    char a2[C23_NAME_CAP];
    char a3[C23_NAME_CAP];
    char a4[C23_NAME_CAP];
    size_t n1 = c23_make_name(ctx, r, a1, sizeof(a1));
    size_t n2 = c23_make_name(ctx, r, a2, sizeof(a2));
    size_t n3 = c23_make_name(ctx, r, a3, sizeof(a3));
    size_t n4 = c23_make_name(ctx, r, a4, sizeof(a4));

    if (n1 == 0u || n2 == 0u || n3 == 0u || n4 == 0u) {
        return false;
    }
    if (!c23_puts(out, "int ") || !c23_put_name(out, a1, n1) ||
        !c23_puts(out, " [ ") || !c23_put_u64(out, dec) ||
        !c23_putln(out, " ] ;")) {
        return false;
    }
    if (!c23_puts(out, "int ") || !c23_put_name(out, a2, n2) ||
        !c23_puts(out, " [ ") || !c23_put_hex(out, hexv) ||
        !c23_putln(out, " ] ;")) {
        return false;
    }
    if (!c23_puts(out, "int ") || !c23_put_name(out, a3, n3) ||
        !c23_puts(out, " [ ") || !c23_put_binary(out, binv) ||
        !c23_putln(out, " ] ;")) {
        return false;
    }
    return c23_puts(out, "int ") && c23_put_name(out, a4, n4) &&
           c23_puts(out, " [ ") &&
           c23_put_decimal_separated(out, sepv) &&
           c23_putln(out, " ] ;");
}

/* 15. function prototypes with named and unnamed parameters */
static bool tpl_prototypes(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char f1[C23_NAME_CAP];
    char f2[C23_NAME_CAP];
    size_t p1 = c23_make_name(ctx, r, f1, sizeof(f1));
    size_t p2 = c23_make_name(ctx, r, f2, sizeof(f2));

    if (p1 == 0u || p2 == 0u) {
        return false;
    }
    return c23_puts(out, "void ") && c23_put_name(out, f1, p1) &&
           c23_putln(out, " ( int , double ) ;") &&
           c23_puts(out, "int ") && c23_put_name(out, f2, p2) &&
           c23_putln(out, " ( char c , int * p ) ;");
}

/* 16. function pointer declarator */
static bool tpl_function_pointer(C23Ctx *ctx, C23Rng *r,
                                 SC_Buffer *out)
{
    char fp[C23_NAME_CAP];
    size_t len = c23_make_name(ctx, r, fp, sizeof(fp));

    if (len == 0u) {
        return false;
    }
    return c23_puts(out, "int ( * ") &&
           c23_put_name(out, fp, len) &&
           c23_putln(out, " ) ( int , double ) ;");
}

/* 17. array of function pointers */
static bool tpl_fnptr_array(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char fpa[C23_NAME_CAP];
    uint64_t bound = 1u + c23_below(r, 8u);
    size_t len = c23_make_name(ctx, r, fpa, sizeof(fpa));

    if (len == 0u) {
        return false;
    }
    return c23_puts(out, "int ( * ") &&
           c23_put_name(out, fpa, len) &&
           c23_puts(out, " [ ") && c23_put_u64(out, bound) &&
           c23_putln(out, " ] ) ( int ) ;");
}

/* 18. struct and union tag declarations (no bodies; distinct tags:
 * struct and union share ONE tag namespace, so the same spelling as
 * both kinds would be a constraint violation). */
static bool tpl_tags(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char stag[C23_NAME_CAP];
    char utag[C23_NAME_CAP];
    size_t s = c23_make_name(ctx, r, stag, sizeof(stag));
    size_t u = c23_make_name(ctx, r, utag, sizeof(utag));

    if (s == 0u || u == 0u) {
        return false;
    }
    return c23_puts(out, "struct ") &&
           c23_put_name(out, stag, s) &&
           c23_putln(out, " ;") &&
           c23_puts(out, "union ") &&
           c23_put_name(out, utag, u) &&
           c23_putln(out, " ;");
}

/* 19. static_assert literal forms (conditions are literals only) */
static bool tpl_static_asserts(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t obj_len = c23_make_name(ctx, r, obj, sizeof(obj));
    uint64_t value = 1u + c23_below(r, 255u);

    if (obj_len == 0u) {
        return false;
    }
    if (!c23_putln(out, "static_assert ( 1 ) ;") ||
        !c23_putln(out, "static_assert ( 'c' ) ;") ||
        !c23_puts(out, "static_assert ( ") ||
        !c23_put_u64(out, value) ||
        !c23_putln(out, " , \"ok\" ) ;")) {
        return false;
    }
    return c23_puts(out, "int ") &&
           c23_put_name(out, obj, obj_len) && c23_putln(out, " ;");
}

/* 20. extern and static storage classes */
static bool tpl_storage(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char ext[C23_NAME_CAP];
    char st[C23_NAME_CAP];
    size_t e = c23_make_name(ctx, r, ext, sizeof(ext));
    size_t s = c23_make_name(ctx, r, st, sizeof(st));

    if (e == 0u || s == 0u) {
        return false;
    }
    return c23_putln(out, "extern long ") &&
           c23_put_name(out, ext, e) &&
           c23_putln(out, " ;") &&
           c23_putln(out, "static unsigned ") &&
           c23_put_name(out, st, s) &&
           c23_putln(out, " ;");
}

/* 21. nested grouping parentheses in a declarator (1..64 levels) */
static bool tpl_nested_parens(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t depth = 1u + (size_t)c23_below(r, 64u);
    size_t len = c23_make_name(ctx, r, obj, sizeof(obj));
    size_t i;

    if (len == 0u) {
        return false;
    }
    if (!c23_puts(out, "int ")) {
        return false;
    }
    for (i = 0u; i < depth; ++i) {
        if (!c23_put_byte(out, '(')) {
            return false;
        }
    }
    if (!c23_put_name(out, obj, len)) {
        return false;
    }
    for (i = 0u; i < depth; ++i) {
        if (!c23_put_byte(out, ')')) {
            return false;
        }
    }
    return c23_putln(out, " ;");
}

/* 22. comma-separated declarator lists */
static bool tpl_comma_list(C23Ctx *ctx, C23Rng *r, SC_Buffer *out)
{
    char a[C23_NAME_CAP];
    char b[C23_NAME_CAP];
    char c[C23_NAME_CAP];
    uint64_t bound = 1u + c23_below(r, 16u);
    size_t na = c23_make_name(ctx, r, a, sizeof(a));
    size_t nb = c23_make_name(ctx, r, b, sizeof(b));
    size_t nc = c23_make_name(ctx, r, c, sizeof(c));

    if (na == 0u || nb == 0u || nc == 0u) {
        return false;
    }
    return c23_puts(out, "int ") && c23_put_name(out, a, na) &&
           c23_puts(out, " , * ") && c23_put_name(out, b, nb) &&
           c23_puts(out, " , ") && c23_put_name(out, c, nc) &&
           c23_puts(out, " [ ") && c23_put_u64(out, bound) &&
           c23_putln(out, " ] ;");
}

/* 23. long identifiers (up to ~120 bytes) */
static bool tpl_long_identifiers(C23Ctx *ctx, C23Rng *r,
                                 SC_Buffer *out)
{
    char obj[C23_NAME_CAP];
    size_t len = c23_make_long_name(ctx, r, obj, sizeof(obj));

    if (len == 0u) {
        return false;
    }
    return c23_puts(out, "int ") && c23_put_name(out, obj, len) &&
           c23_putln(out, " ;");
}

/* ------------------------------------------------------------------ */
/* Weighted template table                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t weight;
    const char *marker; /* section comment, no parens/braces */
    bool (*emit)(C23Ctx *ctx, C23Rng *r, SC_Buffer *out);
} C23Template;

static const C23Template c23_templates[] = {
    { 5u, "object_macro_array", tpl_object_macro_array },
    { 5u, "paste_stringize", tpl_paste_stringize },
    { 4u, "undef_redefine", tpl_undef_redefine },
    { 5u, "if_arith", tpl_if_arith },
    { 4u, "ifdef_chain", tpl_ifdef_chain },
    { 3u, "line_directive", tpl_line_directive },
    { 2u, "null_directive", tpl_null_directive },
    { 3u, "spliced_directive", tpl_spliced_directive },
    { 3u, "spliced_literal", tpl_spliced_literal },
    { 4u, "macro_decl", tpl_macro_decl },
    { 5u, "scalars", tpl_scalars },
    { 4u, "typedef_use", tpl_typedef_use },
    { 4u, "pointer_quals", tpl_pointer_quals },
    { 5u, "array_literal_bounds", tpl_array_literal_bounds },
    { 4u, "prototypes", tpl_prototypes },
    { 4u, "function_pointer", tpl_function_pointer },
    { 3u, "fnptr_array", tpl_fnptr_array },
    { 3u, "tags", tpl_tags },
    { 4u, "static_asserts", tpl_static_asserts },
    { 4u, "storage", tpl_storage },
    { 3u, "nested_parens", tpl_nested_parens },
    { 4u, "comma_list", tpl_comma_list },
    { 3u, "long_identifiers", tpl_long_identifiers }
};

#define C23_TEMPLATE_COUNT \
    (sizeof(c23_templates) / sizeof(c23_templates[0]))

static uint64_t c23_total_weight(void)
{
    uint64_t total = 0u;
    size_t i;

    for (i = 0u; i < C23_TEMPLATE_COUNT; ++i) {
        total += c23_templates[i].weight;
    }
    return total;
}

static const C23Template *c23_pick_template(C23Rng *r)
{
    uint64_t total = c23_total_weight();
    uint64_t ticket = c23_below(r, total);
    size_t i;

    for (i = 0u; i < C23_TEMPLATE_COUNT; ++i) {
        if (ticket < c23_templates[i].weight) {
            return &c23_templates[i];
        }
        ticket -= c23_templates[i].weight;
    }
    return &c23_templates[0]; /* unreachable; total covers the table */
}

/* ------------------------------------------------------------------ */
/* GeneratorOps                                                        */
/* ------------------------------------------------------------------ */

static const char c23_version[] = "custom23 1.0 (spaceyC wave 4)";

static bool custom23_initialize(Generator *generator)
{
    (void)generator; /* in-tree generator: no external tool state */
    return true;
}

/*
 * One file per call: 2..4 template sections (seed-weighted), each
 * preceded by its marker comment. The prologue names the generator
 * and seed (derived from the call, not host state), so a stored
 * failing input is self-describing. The trailing newline keeps every
 * directive and declaration line-terminated.
 */
static bool custom23_generate(Generator *generator, uint64_t seed,
                              const char *output_path)
{
    SC_Arena arena;
    SC_Buffer buffer;
    C23Rng rng;
    C23Ctx ctx;
    size_t sections;
    size_t i;
    SC_Bytes bytes;
    bool ok;

    (void)generator;
    if (output_path == NULL) {
        return false;
    }
    if (sc_arena_init(&arena, 32u * 1024u, 0u) != SC_OK) {
        return false;
    }
    if (sc_buffer_init(&buffer, &arena, 8u * 1024u) != SC_OK) {
        sc_arena_destroy(&arena);
        return false;
    }
    c23_rng_init(&rng, seed);
    ctx.counter = 0u;
    sections = 2u + (size_t)c23_below(&rng, 3u);

    ok = c23_puts(&buffer, "/* custom23 generated input; seed ") &&
         c23_put_hex(&buffer, seed) &&
         c23_putln(&buffer, " */");
    for (i = 0u; ok && i < sections; ++i) {
        const C23Template *tpl = c23_pick_template(&rng);

        ok = c23_puts(&buffer, "/* section: ") &&
             c23_puts(&buffer, tpl->marker) &&
             c23_putln(&buffer, " */") &&
             tpl->emit(&ctx, &rng, &buffer);
    }
    if (ok) {
        ok = c23_put_byte(&buffer, '\n');
    }

    if (!ok) {
        sc_arena_destroy(&arena);
        return false;
    }
    bytes = sc_buffer_bytes(&buffer);
    ok = platform_write_file(output_path, bytes.data, bytes.length);
    sc_arena_destroy(&arena);
    return ok;
}

static void custom23_shutdown(Generator *generator)
{
    (void)generator; /* nothing to release (see generator.c header) */
}

/* Declared extern in testing/fuzz/generator.c (the registry owns the
 * public surface); the local prototype satisfies -Wmissing-prototypes
 * in this translation unit. */
GeneratorInfo custom23_generator_info(void);

const GeneratorOps custom23_generator_ops = {
    "custom23",
    c23_version,
    custom23_initialize,
    custom23_generate,
    custom23_shutdown,
    NULL
};

GeneratorInfo custom23_generator_info(void)
{
    GeneratorInfo info;

    info.name = "custom23";
    info.available = true;
    info.unavailable_reason = NULL;
    return info;
}
