/*
 * C23 integer constant evaluation layer (design sections 2.3, 2.4;
 * milestone M5). Internal seam implementation: the parser layer
 * (src/expression.c) owns grammar, sequencing, diagnostics, and
 * the reduction to selector calls; this file owns every C23
 * integer constant semantic rule: literal parsing and typing,
 * integer promotions, usual arithmetic conversions, operator
 * semantics, and integer conversions.
 *
 * Arithmetic model (design 2.3): every computation runs on uint64_t
 * bit patterns with explicit undefined behavior detection. No host
 * signed operation may overflow; the signed shift right is
 * computed with complement arithmetic, never the host right shift
 * of a negative value. Descriptor convention (uniform across both
 * layers): a signed immediate is stored sign extended to 64 bits;
 * an unsigned immediate is stored masked to its type width.
 *
 * Recorded implementation defined choices (src/expression.h, each
 * probed against gcc 14.2 -std=c23 -pedantic-errors during
 * development and encoded in the tests): signed right shift is an
 * arithmetic shift; an out of range conversion to a signed type
 * wraps modulo 2^N; plain char is signed; the C23 z/uz/zu size_t
 * literal suffixes take the size_t type (unsigned long here).
 *
 * Module boundary (design 3.2): no owned storage; everything runs
 * through the engine's borrowed pointers. Diagnostics are emitted
 * through the parser layer's sc_expr_diag_error and
 * sc_expr_diag_unsupported so wording stays in one module. No
 * stdio, no heap, no recursion.
 */

#include "expression_internal.h"

#include <stdckdint.h>
#include <stdint.h>

/* ---------------------------------------------------------------- */
/* Width, sign, and rank helpers                                     */
/* ---------------------------------------------------------------- */

/*
 * Type width in bytes for the scalar kinds the engine handles.
 * Non scalar or invalid ids return 0; callers diagnose.
 */
uint8_t sc_expr_type_width(SC_ExprEngine *e, uint32_t type_id)
{
    const SC_Type *rec = sc_type_get(e->types, type_id);

    if (rec == NULL) {
        return 0u;
    }
    switch (rec->kind) {
    case SC_TYPE_BOOL:
    case SC_TYPE_CHAR:
    case SC_TYPE_INTEGER:
    case SC_TYPE_POINTER:
        return (uint8_t)rec->size;
    default:
        return 0u;
    }
}

/*
 * Signedness of a scalar record: BOOL is unsigned (its values are
 * 0 and 1); INTEGER and CHAR carry the sign code; plain char is
 * the recorded signed choice.
 */
bool sc_expr_type_unsigned(SC_ExprEngine *e, uint32_t type_id)
{
    const SC_Type *rec = sc_type_get(e->types, type_id);

    if (rec == NULL) {
        return false;
    }
    if (rec->kind == SC_TYPE_BOOL) {
        return true;
    }
    if (rec->kind == SC_TYPE_INTEGER || rec->kind == SC_TYPE_CHAR) {
        /* The sign lives in the masked low bits; INTEGER rows also
         * carry the long long rank bit (src/type.h aux packing; the
         * expression test found the unmasked comparison reporting
         * unsigned long long literals as signed). */
        return (rec->aux_id & SC_TYPE_AUX_SIGN_MASK)
            == (uint32_t)SC_TYPE_SIGN_UNSIGNED;
    }
    return false;
}

/*
 * The integer kinds the constant layer folds. Pointers are M7
 * objects and floats are M9 objects; both are diagnosed by the
 * parser before any fold is attempted.
 */
bool sc_expr_type_integer(SC_ExprEngine *e, uint32_t type_id)
{
    const SC_Type *rec = sc_type_get(e->types, type_id);

    if (rec == NULL) {
        return false;
    }
    return rec->kind == SC_TYPE_BOOL || rec->kind == SC_TYPE_CHAR ||
           rec->kind == SC_TYPE_INTEGER;
}

/*
 * Integer rank (C23 6.3.1.1): bool below char below short below
 * int below long below long long. Long and long long share a width
 * on LP64, so width alone cannot rank them; the builtin ids carry
 * the distinction. The defensive width fallback exists for records
 * this milestone cannot produce (every M5 integer type is a
 * builtin row).
 */
static uint8_t const_type_rank(SC_ExprEngine *e, uint32_t type_id)
{
    switch (type_id) {
    case SC_TYPE_ID_BOOL:
        return 0u;
    case SC_TYPE_ID_CHAR:
    case SC_TYPE_ID_SCHAR:
    case SC_TYPE_ID_UCHAR:
        return 1u;
    case SC_TYPE_ID_SHORT:
    case SC_TYPE_ID_USHORT:
        return 2u;
    case SC_TYPE_ID_INT:
    case SC_TYPE_ID_UINT:
        return 3u;
    case SC_TYPE_ID_LONG:
    case SC_TYPE_ID_ULONG:
        return 4u;
    case SC_TYPE_ID_LLONG:
    case SC_TYPE_ID_ULLONG:
        return 5u;
    default: {
        const SC_Type *rec = sc_type_get(e->types, type_id);

        if (rec == NULL || rec->size > 8u) {
            return 6u;
        }
        if (rec->size <= 1u) {
            return 1u;
        }
        if (rec->size <= 2u) {
            return 2u;
        }
        if (rec->size <= 4u) {
            return 3u;
        }
        return 5u;
    }
    }
}

/*
 * The unsigned counterpart of a signed builtin type, by rank
 * (C23 6.3.1.8): int to unsigned int, long to unsigned long, long
 * long to unsigned long long. Unknown ids return themselves (a
 * defensive no-op documented for the M5 builtin only surface).
 */
static uint32_t const_unsigned_counterpart(uint32_t type_id)
{
    switch (type_id) {
    case SC_TYPE_ID_INT:
        return SC_TYPE_ID_UINT;
    case SC_TYPE_ID_LONG:
        return SC_TYPE_ID_ULONG;
    case SC_TYPE_ID_LLONG:
        return SC_TYPE_ID_ULLONG;
    default:
        return type_id;
    }
}

/*
 * C23 6.3.1.1 integer promotions: a rank below int promotes to
 * int. Int represents every value of those types on this data
 * model (the record widths are 1, 1, 2 against 4), derived from
 * the records, not assumed.
 */
uint32_t sc_expr_promoted_type(SC_ExprEngine *e, uint32_t type_id)
{
    if (const_type_rank(e, type_id) < 3u) {
        return SC_TYPE_ID_INT;
    }
    return type_id;
}

/*
 * C23 6.3.1.8 usual arithmetic conversions for the implemented
 * integer kinds. Both inputs arrive post promotion. Same signedness
 * takes the greater rank; otherwise the unsigned operand wins when
 * its rank is greater or equal; a greater ranked signed type wins
 * only when it is strictly wider, else the conversion takes the
 * unsigned counterpart of the signed type.
 */
uint32_t sc_expr_common_type(SC_ExprEngine *e, uint32_t a,
                             uint32_t b)
{
    uint8_t rank_a;
    uint8_t rank_b;
    bool uns_a;
    bool uns_b;
    uint8_t width_a;
    uint8_t width_b;

    if (a == b) {
        return a;
    }
    rank_a = const_type_rank(e, a);
    rank_b = const_type_rank(e, b);
    uns_a = sc_expr_type_unsigned(e, a);
    uns_b = sc_expr_type_unsigned(e, b);
    width_a = sc_expr_type_width(e, a);
    width_b = sc_expr_type_width(e, b);

    if (uns_a == uns_b) {
        return rank_a > rank_b ? a : b;
    }
    if (uns_a) {
        if (rank_a >= rank_b) {
            return a;
        }
        if (width_b > width_a) {
            return b;
        }
        return const_unsigned_counterpart(b);
    }
    if (rank_b >= rank_a) {
        return b;
    }
    if (width_a > width_b) {
        return a;
    }
    return const_unsigned_counterpart(a);
}

/* ---------------------------------------------------------------- */
/* Bit helpers (no host UB anywhere)                                 */
/* ---------------------------------------------------------------- */

/* Low bits mask for a width in bytes. */
static uint64_t const_bits_mask(uint8_t width_bytes)
{
    uint64_t bits = (uint64_t)width_bytes * UINT64_C(8);

    if (bits >= UINT64_C(64)) {
        return UINT64_MAX;
    }
    return (UINT64_C(1) << bits) - UINT64_C(1);
}

/* Minimum value of a signed type, sign extended to 64 bits. */
static int64_t const_signed_min(uint8_t width_bytes)
{
    return (int64_t)(~(const_bits_mask(width_bytes) >> 1));
}

/* Maximum value of a signed type, as uint64. */
static uint64_t const_signed_max(uint8_t width_bytes)
{
    return const_bits_mask(width_bytes) >> 1;
}

/* Sign extends the low width_bytes bytes of value to 64 bits. */
static uint64_t const_sign_extend(uint64_t value,
                                  uint8_t width_bytes)
{
    uint64_t bits = (uint64_t)width_bytes * UINT64_C(8);

    if (bits == 0u || bits >= UINT64_C(64)) {
        return value;
    }
    if ((value & (UINT64_C(1) << (bits - 1u))) == 0u) {
        return value;
    }
    return value | ~const_bits_mask(width_bytes);
}

/*
 * Arithmetic shift right without the host right shift of a
 * negative value: complement, unsigned shift, complement back
 * (design 2.3: no reliance on host implementation defined
 * behavior for target semantics).
 */
static uint64_t const_sar(uint64_t value, uint64_t count)
{
    return ~((~value) >> count);
}

/* ---------------------------------------------------------------- */
/* Literal parsing                                                   */
/* ---------------------------------------------------------------- */

/* Literal suffix classes. */
typedef enum {
    SUF_NONE = 0,
    SUF_U,
    SUF_L,
    SUF_UL,
    SUF_LL,
    SUF_ULL,
    SUF_Z
} ConstSuffix;

/*
 * Parses the suffix letters at s[at..len). The C23 size_t suffix
 * family (z, uz, zu) combines z with u only. Returns false for a
 * malformed order; *is_float marks an f/F suffix, which the caller
 * reports as the unsupported floating constant form.
 */
static bool const_parse_suffix(const char *s, size_t len, size_t at,
                               ConstSuffix *out, bool *is_float)
{
    bool saw_u = false;
    bool saw_l = false;
    bool saw_ll = false;
    bool saw_z = false;
    size_t i = at;

    *is_float = false;
    while (i < len) {
        char c = s[i];

        if (c == 'u' || c == 'U') {
            /* u combines with z in both orders (uz and zu) but
             * never repeats (the expression test found the zu
             * order rejected by an over strict guard). */
            if (saw_u) {
                return false;
            }
            saw_u = true;
        } else if (c == 'l' || c == 'L') {
            if (saw_ll || saw_z) {
                return false;
            }
            if (saw_l) {
                saw_l = false;
                saw_ll = true;
            } else {
                saw_l = true;
            }
        } else if (c == 'z' || c == 'Z') {
            if (saw_z || saw_l || saw_ll) {
                return false;
            }
            saw_z = true;
        } else if (c == 'f' || c == 'F') {
            *is_float = true;
            return false;
        } else {
            return false;
        }
        ++i;
    }
    if (saw_z) {
        *out = SUF_Z; /* z, uz, zu */
        return true;
    }
    if (saw_u && saw_ll) {
        *out = SUF_ULL;
        return true;
    }
    if (saw_ll) {
        *out = SUF_LL;
        return true;
    }
    if (saw_u && saw_l) {
        *out = SUF_UL;
        return true;
    }
    if (saw_u) {
        *out = SUF_U;
        return true;
    }
    if (saw_l) {
        *out = SUF_L;
        return true;
    }
    *out = SUF_NONE;
    return true;
}

/*
 * First fit literal typing (C23 6.4.3.2, the LP64 rows of the type
 * table). Returns SC_TYPE_ID_NONE when no candidate represents the
 * value: the caller diagnoses.
 */
static uint32_t const_fit_type(ConstSuffix suffix, bool decimal,
                               uint64_t value)
{
    switch (suffix) {
    case SUF_Z:
        /* C23 z/uz/zu: size_t. Probe: gcc 14.2 -std=c23
         * -pedantic-errors accepts `int a[(sizeof(1zu)==8)?1:-1];`
         * with 1zu of type unsigned long. */
        return SC_TYPE_ID_ULONG;
    case SUF_U:
        return value <= UINT32_MAX ? SC_TYPE_ID_UINT
                                   : SC_TYPE_ID_ULONG;
    case SUF_UL:
        return SC_TYPE_ID_ULONG;
    case SUF_LL:
        /* C23 6.4.3.2: a DECIMAL literal with the ll suffix takes
         * the signed candidates only (NONE when out of range);
         * an octal, hex, or binary literal that exceeds the
         * signed range falls back to unsigned long long (the
         * same rule the unsuffixed non decimal row below follows).
         * Probe: gcc 14.2 -std=c2x accepts
         * `int a[(sizeof(0x8000000000000000LL)==8)?1:-1];` with
         * _Generic(0x8000000000000000LL, unsigned long long: 1)
         * selecting the unsigned row. */
        if (value <= const_signed_max(8)) {
            return SC_TYPE_ID_LLONG;
        }
        return decimal ? SC_TYPE_ID_NONE : SC_TYPE_ID_ULLONG;
    case SUF_ULL:
        return SC_TYPE_ID_ULLONG;
    case SUF_L:
        /* The l suffix follows the same decimal versus non
         * decimal split (C23 6.4.3.2): 0x8000000000000000L is
         * unsigned long (probed: gcc accepts
         * `int a[(sizeof(0x8000000000000000L)==8)?1:-1];`), while
         * a decimal literal beyond the signed range has no type. */
        if (value <= const_signed_max(8)) {
            return SC_TYPE_ID_LONG;
        }
        return decimal ? SC_TYPE_ID_NONE : SC_TYPE_ID_ULONG;
    case SUF_NONE:
        break;
    }
    if (decimal) {
        /* Decimal without suffix: the signed candidates only. */
        if (value <= const_signed_max(4)) {
            return SC_TYPE_ID_INT;
        }
        if (value <= const_signed_max(8)) {
            return SC_TYPE_ID_LONG;
        }
        /* long long shares the long range: a larger decimal
         * literal fits no signed type (a GCC probe agrees:
         * `long long x = 9223372036854775808;` is diagnosed). */
        return SC_TYPE_ID_NONE;
    }
    /* Octal, hex, binary: the six type sequence. */
    if (value <= const_signed_max(4)) {
        return SC_TYPE_ID_INT;
    }
    if (value <= UINT32_MAX) {
        return SC_TYPE_ID_UINT;
    }
    if (value <= const_signed_max(8)) {
        return SC_TYPE_ID_LONG;
    }
    return SC_TYPE_ID_ULONG;
}

/* Builds the immediate descriptor for one integer literal. */
static SC_Status const_int_literal(SC_ExprEngine *e,
                                   const SC_Token *tok,
                                   const char *s, size_t len,
                                   SC_Value *out)
{
    size_t i = 0u;
    bool decimal = true;
    uint8_t radix = 10u;
    uint64_t value = 0u;
    bool overflow = false;
    bool is_float = false;
    ConstSuffix suffix = SUF_NONE;
    uint32_t type_id;

    if (len >= 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        radix = 16u;
        decimal = false;
        i = 2u;
    } else if (len >= 2u && s[0] == '0' &&
               (s[1] == 'b' || s[1] == 'B')) {
        radix = 2u;
        decimal = false;
        i = 2u;
    } else if (len >= 2u && s[0] == '0') {
        radix = 8u;
        decimal = false;
        i = 1u;
    }

    /* Floating shape detection: a '.', a decimal exponent, or a
     * hex exponent marks the unsupported floating form (design
     * 2.3: no unverified host conversion). */
    {
        size_t j = i;

        while (j < len) {
            char c = s[j];

            if (c == '\'') {
                ++j;
                continue;
            }
            if (c == '.') {
                is_float = true;
                break;
            }
            if (decimal && (c == 'e' || c == 'E') && j > i) {
                is_float = true;
                break;
            }
            if (radix == 16u && (c == 'p' || c == 'P') &&
                j > i) {
                is_float = true;
                break;
            }
            ++j;
        }
    }
    if (is_float) {
        sc_expr_diag_unsupported(e, tok, "floating constant",
                                 "M9");
        return SC_ERROR;
    }
    if (i >= len) {
        sc_expr_diag_error(e, tok, "malformed numeric literal");
        return SC_ERROR;
    }

    while (i < len) {
        char c = s[i];
        uint64_t digit;
        uint64_t next = value;

        if (c == '\'') {
            ++i;
            continue;
        }
        if (c >= '0' && c <= '9') {
            digit = (uint64_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (uint64_t)(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = (uint64_t)(c - 'A') + 10u;
        } else {
            break;
        }
        if (digit >= (uint64_t)radix) {
            if (radix == 8u && digit < 10u) {
                sc_expr_diag_error(e, tok,
                                   "invalid digit in an octal "
                                   "literal");
                return SC_ERROR;
            }
            break;
        }
        if (ckd_mul(&next, next, (uint64_t)radix)) {
            overflow = true;
        } else if (ckd_add(&next, next, digit)) {
            overflow = true;
        } else {
            value = next;
        }
        ++i;
    }

    if (!const_parse_suffix(s, len, i, &suffix, &is_float)) {
        if (is_float) {
            sc_expr_diag_unsupported(e, tok,
                                     "floating constant", "M9");
            return SC_ERROR;
        }
        sc_expr_diag_error(e, tok,
                           "invalid suffix on an integer "
                           "literal");
        return SC_ERROR;
    }
    if (overflow) {
        sc_expr_diag_error(e, tok,
                           "integer literal is too large for "
                           "every type in its set");
        return SC_ERROR;
    }

    type_id = const_fit_type(suffix, decimal, value);
    if (type_id == SC_TYPE_ID_NONE) {
        sc_expr_diag_error(e, tok,
                           "integer literal is too large for "
                           "every type in its set");
        return SC_ERROR;
    }

    out->type_id = type_id;
    out->kind = SC_LOC_IMMEDIATE;
    out->escape_value_node = SC_ESCAPE_NODE_NONE;
    out->object_node = SC_ESCAPE_NODE_NONE;
    out->reserved = 0u;
    out->location = -1;
    if (sc_expr_type_unsigned(e, type_id)) {
        out->flags = SC_VALUE_UNSIGNED;
        out->u.scalar = value & const_bits_mask(
                                  sc_expr_type_width(e, type_id));
    } else {
        out->flags = 0u;
        out->u.scalar = const_sign_extend(
            value, sc_expr_type_width(e, type_id));
    }
    return SC_OK;
}

/* One character unit parse result. */
typedef enum {
    CHAR_UNIT_OK = 0,
    CHAR_UNIT_MALFORMED,
    CHAR_UNIT_UNSUPPORTED
} CharUnitStatus;

/*
 * Parses one character unit (a plain byte or one escape) at
 * s[at..len) of a character constant body. On success *out is the
 * code and *next the index after the unit.
 */
static CharUnitStatus const_char_unit(const char *s, size_t len,
                                      size_t at, uint64_t *out,
                                      size_t *next)
{
    if (s[at] != '\\') {
        *out = (uint64_t)(unsigned char)s[at];
        *next = at + 1u;
        return CHAR_UNIT_OK;
    }
    if (at + 1u >= len) {
        return CHAR_UNIT_MALFORMED;
    }
    switch (s[at + 1u]) {
    case 'n': *out = 10u; *next = at + 2u; return CHAR_UNIT_OK;
    case 't': *out = 9u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'r': *out = 13u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'a': *out = 7u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'b': *out = 8u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'f': *out = 12u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'v': *out = 11u; *next = at + 2u; return CHAR_UNIT_OK;
    case '\\': *out = 92u; *next = at + 2u; return CHAR_UNIT_OK;
    case '\'': *out = 39u; *next = at + 2u; return CHAR_UNIT_OK;
    case '"': *out = 34u; *next = at + 2u; return CHAR_UNIT_OK;
    case '?': *out = 63u; *next = at + 2u; return CHAR_UNIT_OK;
    case 'x': {
        uint64_t v = 0u;
        size_t digits = 0u;
        size_t i = at + 2u;

        while (i < len && digits < 2u) {
            char c = s[i];

            if (c >= '0' && c <= '9') {
                v = (v << 4) | (uint64_t)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v = (v << 4) | (uint64_t)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v = (v << 4) | (uint64_t)(c - 'A' + 10);
            } else {
                break;
            }
            ++i;
            ++digits;
        }
        if (digits == 0u) {
            return CHAR_UNIT_MALFORMED;
        }
        *out = v;
        *next = i;
        return CHAR_UNIT_OK;
    }
    default: {
        if (s[at + 1u] >= '0' && s[at + 1u] <= '7') {
            uint64_t v = 0u;
            size_t digits = 0u;
            size_t i = at + 1u;

            while (i < len && digits < 3u && s[i] >= '0' &&
                   s[i] <= '7') {
                v = (v << 3) | (uint64_t)(s[i] - '0');
                ++i;
                ++digits;
            }
            *out = v;
            *next = i;
            return CHAR_UNIT_OK;
        }
        return CHAR_UNIT_UNSUPPORTED;
    }
    }
}

/*
 * Character constants (the M4 basic forms; src/parser.c records
 * the accepted set). The value is the character under the signed
 * plain char choice; the type is int.
 * Probe: gcc 14.2 -std=c23 -pedantic-errors accepts
 * `_Static_assert('a' == 97, "");` and
 * `_Static_assert(sizeof('a') == 4, "");`.
 */
static SC_Status const_char_literal(SC_ExprEngine *e,
                                    const SC_Token *tok,
                                    const char *s, size_t len,
                                    SC_Value *out)
{
    size_t i = 1u;
    size_t units = 0u;
    uint64_t code = 0u;

    if (len < 3u || s[0] != '\'') {
        sc_expr_diag_error(e, tok, "malformed character constant");
        return SC_ERROR;
    }
    while (i + 1u < len && s[i] != '\'') {
        uint64_t one = 0u;
        size_t next = i;
        CharUnitStatus unit;

        if (units >= 1u) {
            /* Multi character constants are implementation
             * defined and diagnosed per the recorded M4
             * deviation, matching src/parser.c. */
            sc_expr_diag_unsupported(e, tok,
                                     "multi character constant",
                                     "M8");
            return SC_ERROR;
        }
        unit = const_char_unit(s, len, i, &one, &next);
        if (unit == CHAR_UNIT_MALFORMED) {
            sc_expr_diag_error(e, tok,
                               "malformed character constant");
            return SC_ERROR;
        }
        if (unit == CHAR_UNIT_UNSUPPORTED) {
            sc_expr_diag_error(e, tok,
                               "unsupported escape in a "
                               "character constant");
            return SC_ERROR;
        }
        code = one;
        units++;
        i = next;
    }
    if (units != 1u || i + 1u != len || s[i] != '\'') {
        sc_expr_diag_error(e, tok, "malformed character constant");
        return SC_ERROR;
    }

    out->type_id = SC_TYPE_ID_INT;
    out->kind = SC_LOC_IMMEDIATE;
    out->escape_value_node = SC_ESCAPE_NODE_NONE;
    out->object_node = SC_ESCAPE_NODE_NONE;
    out->reserved = 0u;
    out->location = -1;
    out->flags = 0u;
    /* Plain char is signed (recorded choice, design 1.3): a code
     * above 127 reads back negative through the char type.
     * Probe: gcc 14.2 -std=c23 -pedantic-errors accepts
     * `_Static_assert('\xff' == -1, "");`. */
    out->u.scalar = code > 127u
                        ? const_sign_extend(code & UINT64_C(0xff),
                                            1)
                        : code;
    return SC_OK;
}

/*
 * Public literal entry: routes by token kind and consumes the
 * spelling immediately (the sc_pp_spelling view is valid only
 * until the next pull, the preprocessor.h contract).
 */
SC_Status sc_expr_const_literal(SC_ExprEngine *e, const SC_Token *tok,
                                SC_Value *out)
{
    SC_String spelling;
    SC_Status status;

    if (tok->kind == SC_TOKEN_CHAR_CONST) {
        if ((tok->flags & SC_TOKEN_FLAG_PREFIXED) != 0u) {
            sc_expr_diag_unsupported(e, tok,
                                     "prefixed character constant",
                                     "M8");
            return SC_ERROR;
        }
        status = sc_pp_spelling(e->pp, tok, &spelling);
        if (status != SC_OK) {
            return status;
        }
        return const_char_literal(e, tok, spelling.data,
                                  spelling.length, out);
    }
    if (tok->kind != SC_TOKEN_PP_NUMBER) {
        sc_expr_diag_error(e, tok, "expected a constant");
        return SC_ERROR;
    }
    status = sc_pp_spelling(e->pp, tok, &spelling);
    if (status != SC_OK) {
        return status;
    }
    return const_int_literal(e, tok, spelling.data,
                             spelling.length, out);
}

/*
 * The bool keywords. C23 gives true and false the type bool; the
 * conversions promote on use.
 * Probe: gcc 14.2 -std=c23 -pedantic-errors accepts
 * `_Static_assert(_Generic(true, bool: 1, default: 0), "");`.
 */
SC_Status sc_expr_const_bool(SC_ExprEngine *e, bool value,
                             SC_Value *out)
{
    (void)e;
    out->type_id = SC_TYPE_ID_BOOL;
    out->kind = SC_LOC_IMMEDIATE;
    out->flags = SC_VALUE_UNSIGNED;
    out->u.scalar = value ? UINT64_C(1) : UINT64_C(0);
    out->location = -1;
    out->escape_value_node = SC_ESCAPE_NODE_NONE;
    out->object_node = SC_ESCAPE_NODE_NONE;
    out->reserved = 0u;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Conversions                                                       */
/* ---------------------------------------------------------------- */

/*
 * Integer conversion to a target type (C23 6.3.1.3): to unsigned
 * wraps modulo 2^N; to signed wraps into range under the recorded
 * modulo choice. Signed results keep the sign extended stored
 * convention.
 */
SC_Value sc_expr_const_convert(SC_ExprEngine *e, uint32_t to_type,
                               const SC_Value *v)
{
    SC_Value out = *v;
    uint8_t width = sc_expr_type_width(e, to_type);

    out.type_id = to_type;
    if (width == 0u) {
        return out;
    }
    {
        const SC_Type *rec = sc_type_get(e->types, to_type);

        if (rec != NULL && rec->kind == SC_TYPE_BOOL) {
            /* C23 6.3.1.2: conversion to bool NORMALIZES: any
             * nonzero value becomes 1 (and 0 stays 0). The bool
             * record's width is 1, but the semantics are not a
             * uint8 mask, so the check runs before the generic
             * masking paths. Probe: gcc 14.2 -std=c2x accepts
             * `_Static_assert((_Bool)2 == 1, "");`. */
            out.flags |= SC_VALUE_UNSIGNED;
            out.u.scalar = v->u.scalar != 0u ? UINT64_C(1)
                                             : UINT64_C(0);
            return out;
        }
    }
    if (sc_expr_type_unsigned(e, to_type)) {
        out.flags |= SC_VALUE_UNSIGNED;
        out.u.scalar = v->u.scalar & const_bits_mask(width);
    } else {
        out.flags &= (uint8_t)~SC_VALUE_UNSIGNED;
        out.u.scalar = const_sign_extend(
            v->u.scalar & const_bits_mask(width), width);
    }
    return out;
}

/* ---------------------------------------------------------------- */
/* Constant folding                                                  */
/* ---------------------------------------------------------------- */

/*
 * Folds one semantic operation over immediate operands. Returns
 * false for forms outside the constant layer (was_error false) or
 * after diagnosing undefined behavior (was_error true). The short
 * circuit operators and the conditional operator are the parser's
 * branch discipline; arithmetic, bitwise, shift, and comparison
 * operators fold here.
 *
 * Diagnostics carry no operator token: the helper falls back to
 * the engine's current token location (the parser layer's
 * documented sc_expr_diag_error contract).
 */
bool sc_expr_const_fold(SC_ExprEngine *e, SC_SemanticOp op,
                        uint32_t result_type, const SC_Value *a,
                        const SC_Value *b, SC_Value *out,
                        bool *was_error)
{
    uint8_t width = sc_expr_type_width(e, result_type);
    bool result_unsigned = sc_expr_type_unsigned(e, result_type);
    uint64_t va;
    uint64_t vb = 0u;
    uint64_t r;

    *was_error = false;
    if (a == NULL || a->kind != SC_LOC_IMMEDIATE || width == 0u) {
        return false;
    }
    va = a->u.scalar;
    if (b != NULL) {
        if (b->kind != SC_LOC_IMMEDIATE) {
            return false;
        }
        vb = b->u.scalar;
    }

    switch (op) {
    case SC_SEMOP_MOVE:
        r = va;
        break;
    case SC_SEMOP_ADD:
    case SC_SEMOP_SUB:
    case SC_SEMOP_MUL:
        if (result_unsigned) {
            /* Unsigned arithmetic wraps (C23 6.2.5). */
            if (op == SC_SEMOP_ADD) {
                r = va + vb;
            } else if (op == SC_SEMOP_SUB) {
                r = va - vb;
            } else {
                r = va * vb;
            }
            r &= const_bits_mask(width);
        } else {
            int64_t sa = (int64_t)va;
            int64_t sb = (int64_t)vb;
            int64_t sr = 0;

            if ((op == SC_SEMOP_ADD &&
                 ckd_add(&sr, sa, sb)) ||
                (op == SC_SEMOP_SUB &&
                 ckd_sub(&sr, sa, sb)) ||
                (op == SC_SEMOP_MUL &&
                 ckd_mul(&sr, sa, sb))) {
                *was_error = true;
                sc_expr_diag_fold_ub(e, "signed overflow in a constant "
                        "expression");
                return false;
            }
            /*
             * Width range check: the operands arrive post
             * conversion in the RESULT type, so sr is exact at
             * int64 width; a value that fits int64 but not the
             * result type's width is signed overflow AT THE
             * TARGET and must not be silently masked to the type
             * width (the W5 review blocker: 2000000000+2000000000
             * wrapped to a negative int with no diagnostic).
             * const_signed_max(width) is at most INT64_MAX for
             * every folded width, so the int64 comparison is
             * exact. Probe: gcc rejects
             * `int a[2000000000+2000000000];` with an integer
             * overflow diagnostic.
             */
            if (sr < const_signed_min(width)
                || sr > (int64_t)const_signed_max(width)) {
                *was_error = true;
                sc_expr_diag_fold_ub(e, "signed overflow in a constant "
                        "expression");
                return false;
            }
            r = (uint64_t)sr;
        }
        break;
    case SC_SEMOP_DIV:
    case SC_SEMOP_MOD:
        if (vb == 0u) {
            *was_error = true;
            sc_expr_diag_fold_ub(e, "division by zero in a constant "
                        "expression");
            return false;
        }
        if (result_unsigned) {
            r = (op == SC_SEMOP_DIV ? va / vb : va % vb) &
                const_bits_mask(width);
        } else {
            int64_t sa = (int64_t)va;
            int64_t sb = (int64_t)vb;

            if (sa == const_signed_min(width) && sb == -1) {
                *was_error = true;
                sc_expr_diag_fold_ub(e, "signed division overflow in a "
                        "constant expression");
                return false;
            }
            r = (uint64_t)(op == SC_SEMOP_DIV ? sa / sb
                                              : sa % sb);
        }
        break;
    case SC_SEMOP_AND:
        r = va & vb;
        break;
    case SC_SEMOP_OR:
        r = va | vb;
        break;
    case SC_SEMOP_XOR:
        r = va ^ vb;
        break;
    case SC_SEMOP_NOT:
        r = ~va;
        break;
    case SC_SEMOP_NEG:
        if (result_unsigned) {
            r = (~va + UINT64_C(1)) & const_bits_mask(width);
        } else {
            int64_t sa = (int64_t)va;
            int64_t sr;

            /* The width check is already exact here (verified in
             * the W5 review): the operand is stored sign extended
             * in the RESULT type's range, so negation overflows
             * exactly when sa is the width's signed minimum
             * (const_signed_min(width)); the ckd_sub guard is the
             * int64 level backstop (reachable only at width 8,
             * where it coincides with the width check). */
            if (sa == const_signed_min(width) ||
                ckd_sub(&sr, (int64_t)0, sa)) {
                *was_error = true;
                sc_expr_diag_fold_ub(e, "signed overflow in a constant "
                        "expression");
                return false;
            }
            r = (uint64_t)sr;
        }
        break;
    case SC_SEMOP_SHL:
    case SC_SEMOP_SAR:
    case SC_SEMOP_SHR: {
        uint64_t bits = (uint64_t)width * UINT64_C(8);

        if (vb >= bits) {
            *was_error = true;
            sc_expr_diag_fold_ub(e, "shift count is not less than the "
                        "operand width in a constant "
                        "expression");
            return false;
        }
        if (op == SC_SEMOP_SHL) {
            if (result_unsigned) {
                r = (va << vb) & const_bits_mask(width);
            } else {
                int64_t sa = (int64_t)va;
                uint64_t limit;

                if (sa < 0) {
                    /* C23 6.5.9: left shifting a negative value
                     * is undefined behavior. */
                    *was_error = true;
                    sc_expr_diag_fold_ub(e, "left shift of a negative value in "
                        "a constant expression");
                    return false;
                }
                /* Representable check: sa * 2^count must fit the
                 * signed width; bits-1-count stays in [0, 63]
                 * because count < bits <= 64. */
                limit = UINT64_C(1) << (bits - 1u - vb);
                if ((uint64_t)sa >= limit) {
                    *was_error = true;
                    sc_expr_diag_fold_ub(e, "left shift overflow in a constant "
                        "expression");
                    return false;
                }
                r = (uint64_t)sa << vb;
            }
        } else if (op == SC_SEMOP_SHR) {
            r = (va >> vb) & const_bits_mask(width);
        } else {
            /* Signed right shift: arithmetic, the recorded
             * implementation defined choice. */
            r = const_sar(va, vb);
        }
        break;
    }
    case SC_SEMOP_CMP_LT:
    case SC_SEMOP_CMP_GT:
    case SC_SEMOP_CMP_LE:
    case SC_SEMOP_CMP_GE:
    case SC_SEMOP_CMP_EQ:
    case SC_SEMOP_CMP_NE: {
        bool cmp;

        /* The operands arrive in the post conversion common type;
         * the comparison runs in that type's signedness. */
        if (result_unsigned) {
            uint64_t ma = va & const_bits_mask(width);
            uint64_t mb = vb & const_bits_mask(width);

            cmp = op == SC_SEMOP_CMP_LT ? ma < mb
                 : op == SC_SEMOP_CMP_GT ? ma > mb
                 : op == SC_SEMOP_CMP_LE ? ma <= mb
                 : op == SC_SEMOP_CMP_GE ? ma >= mb
                 : op == SC_SEMOP_CMP_EQ ? ma == mb
                                         : ma != mb;
        } else {
            int64_t sa = (int64_t)va;
            int64_t sb = (int64_t)vb;

            cmp = op == SC_SEMOP_CMP_LT ? sa < sb
                 : op == SC_SEMOP_CMP_GT ? sa > sb
                 : op == SC_SEMOP_CMP_LE ? sa <= sb
                 : op == SC_SEMOP_CMP_GE ? sa >= sb
                 : op == SC_SEMOP_CMP_EQ ? sa == sb
                                         : sa != sb;
        }
        /* The comparison result has type int (C23 6.5.9). */
        out->type_id = SC_TYPE_ID_INT;
        out->kind = SC_LOC_IMMEDIATE;
        out->flags = 0u;
        out->u.scalar = cmp ? UINT64_C(1) : UINT64_C(0);
        out->location = -1;
        out->escape_value_node = SC_ESCAPE_NODE_NONE;
        out->object_node = SC_ESCAPE_NODE_NONE;
        out->reserved = 0u;
        return true;
    }
    default:
        /* LOAD, STORE, BRANCH, JUMP, and unknown operations are
         * the parser's or the selector's business. */
        return false;
    }

    out->type_id = result_type;
    out->kind = SC_LOC_IMMEDIATE;
    out->escape_value_node = SC_ESCAPE_NODE_NONE;
    out->object_node = SC_ESCAPE_NODE_NONE;
    out->reserved = 0u;
    out->location = -1;
    if (result_unsigned) {
        out->flags = SC_VALUE_UNSIGNED;
        out->u.scalar = r & const_bits_mask(width);
    } else {
        out->flags = 0u;
        out->u.scalar = const_sign_extend(
            r & const_bits_mask(width), width);
    }
    return true;
}

/* ---------------------------------------------------------------- */
/* Operator maps                                                     */
/* ---------------------------------------------------------------- */

/*
 * Binary token kind to semantic operation. Right shift maps to
 * SHR; the parser requests SAR for a signed common type (the
 * recorded arithmetic shift choice).
 */
SC_SemanticOp sc_expr_binop_semantic(uint16_t token_kind)
{
    switch (token_kind) {
    case SC_TOKEN_STAR: return SC_SEMOP_MUL;
    case SC_TOKEN_SLASH: return SC_SEMOP_DIV;
    case SC_TOKEN_PERCENT: return SC_SEMOP_MOD;
    case SC_TOKEN_PLUS: return SC_SEMOP_ADD;
    case SC_TOKEN_MINUS: return SC_SEMOP_SUB;
    case SC_TOKEN_LSHIFT: return SC_SEMOP_SHL;
    case SC_TOKEN_RSHIFT: return SC_SEMOP_SHR;
    case SC_TOKEN_LT: return SC_SEMOP_CMP_LT;
    case SC_TOKEN_GT: return SC_SEMOP_CMP_GT;
    case SC_TOKEN_LE: return SC_SEMOP_CMP_LE;
    case SC_TOKEN_GE: return SC_SEMOP_CMP_GE;
    case SC_TOKEN_EQ: return SC_SEMOP_CMP_EQ;
    case SC_TOKEN_NE: return SC_SEMOP_CMP_NE;
    case SC_TOKEN_AMP: return SC_SEMOP_AND;
    case SC_TOKEN_PIPE: return SC_SEMOP_OR;
    case SC_TOKEN_CARET: return SC_SEMOP_XOR;
    default: return SC_SEMOP_COUNT;
    }
}

/*
 * Prefix unary token kind to semantic operation. Logical not is a
 * comparison against zero built by the parser; unary plus is a
 * parser retype; address of, dereference, and sizeof are parser
 * business.
 */
SC_SemanticOp sc_expr_unop_semantic(uint16_t token_kind)
{
    switch (token_kind) {
    case SC_TOKEN_MINUS: return SC_SEMOP_NEG;
    case SC_TOKEN_TILDE: return SC_SEMOP_NOT;
    default: return SC_SEMOP_COUNT;
    }
}
