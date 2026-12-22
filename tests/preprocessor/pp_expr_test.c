#include "interner.h"
#include "lexer.h"
#include "pp_expr.h"
#include "scstd/base.h"
#include "scstd/diagnostic.h"
#include "scstd/string.h"
#include "test_harness.h"
#include "token.h"

#include <stddef.h>
/*
 * Preprocessing integer-expression evaluator tests (pp_expr.h
 * contract, C23 6.10.1). Expressions flow through a memory token
 * source built with the real wave 1 lexer (the MemSource pattern
 * from macro_test.c): tokens up to a fixed cap, identifiers interned
 * into a test-owned interner with value=id, a final EOF token that
 * repeats forever, and a spelling resolver slicing the expression
 * text at (offset, length).
 *
 * evaluate() runs one complete create/evaluate/destroy cycle and
 * reports both the SC_PpValue and the error/fatal diagnostic delta
 * across the whole cycle, so lexer diagnostics (multi-character and
 * prefixed character constants) are counted too. Invalid results
 * are asserted to leave value 0.
 *
 * Covered: constant forms (radixes, suffixes, digit separators,
 * INT64_MAX/UINT64_MAX), constant errors (too large, floating
 * forms), character constants and escapes, identifier and keyword
 * treatment (identifiers are 0, true/false keywords, `defined`
 * diagnosed), precedence and associativity, two's-complement bit
 * results, division/modulo truncation and by-zero diagnostics,
 * short-circuit and ternary suppression of unevaluated sides, shift
 * range diagnostics, the signed/unsigned comparison conversion
 * pitfall, ternary associativity, grouping parentheses, syntax
 * errors, evaluator reuse across cycles, and the create argument
 * contract.
 *
 * Review board additions: keywords other than true/false evaluate
 * as 0 (C23 6.10.1p4), the hex uintmax_t fallback versus the
 * diagnosed decimal overflow rule, the C23 suffix grammar shapes,
 * suppression of the not taken ternary side versus the diagnosed
 * taken middle, unary operators applied to suppressed values,
 * stack growth under deep nesting plus same instance reuse, exact
 * result signedness of comparisons and bitwise operators, the high
 * bit character constant rule, the remaining bitwise, equality,
 * and relational operators, exact diagnostic counts, and the
 * silent abort on a non SC_OK token source status.
 */

static uint32_t test_diag_errors;
static SC_Interner *test_interner; /* owned by each evaluate call */

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    (void)location;
    (void)message;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        test_diag_errors++;
    }
}

static void pp_expr_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

/* ---- memory token source ------------------------------------------------- */

/* Capacity of the memory token source. Raised from 64 to 256 for
 * the deep nesting and long chain tests: an 80 deep paren group
 * is 161 tokens and a 120 term sum is 239 tokens; mem_text asserts
 * the bound with room for the repeating EOF sentinel. */
#define MEM_MAX_TOKENS 256u

typedef struct {
    SC_Token tokens[MEM_MAX_TOKENS];
    size_t count;
    size_t cursor;
    const char *text; /* backing text for the spelling resolver */
} MemSource;

static SC_Token mem_eof_token(void)
{
    SC_Token eof;
    eof.kind = SC_TOKEN_EOF;
    eof.flags = SC_TOKEN_FLAG_NONE;
    eof.value = 0u;
    eof.offset = 0u;
    eof.length = 0u;
    eof.file_id = 1u;
    return eof;
}

static SC_Status mem_source_pull(void *user, SC_Token *out)
{
    MemSource *mem = (MemSource *)user;

    if (mem->cursor >= mem->count || mem->cursor >= MEM_MAX_TOKENS) {
        *out = mem_eof_token();
        return SC_OK;
    }
    *out = mem->tokens[mem->cursor];
    if (mem->tokens[mem->cursor].kind != SC_TOKEN_EOF) {
        mem->cursor++;
    } else {
        mem->cursor = MEM_MAX_TOKENS; /* EOF repeats: freeze */
    }
    return SC_OK;
}

static SC_String mem_spell(void *user, const SC_Token *token)
{
    MemSource *mem = (MemSource *)user;
    SC_String out;

    out.data = mem->text + token->offset;
    out.length = token->length;
    return out;
}

/* Builds a MemSource from expression text with the real lexer;
 * identifiers are interned and their ids stored in token.value. */
static void mem_text(MemSource *mem, const char *text)
{
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Token token;
    size_t count = 0u;
    size_t text_len = 0u;

    while (text[text_len] != '\0') {
        ++text_len;
    }

    mem->text = text;
    mem->count = 0u;
    mem->cursor = 0u;

    input.data = text;
    input.length = text_len;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    for (;;) {
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        if (token.kind == SC_TOKEN_EOF) {
            break;
        }
        SC_TEST_ASSERT(count + 1u < MEM_MAX_TOKENS);
        if (token.kind == SC_TOKEN_IDENTIFIER) {
            SC_String spelling;
            uint32_t id = 0u;
            spelling.data = text + token.offset;
            spelling.length = token.length;
            SC_TEST_ASSERT(sc_interner_intern(test_interner, spelling,
                                              &id) == SC_OK);
            token.value = id;
        }
        mem->tokens[count++] = token;
    }
    mem->tokens[count] = mem_eof_token();
    mem->count = count + 1u;
    sc_lexer_destroy(lexer);
}

/* ---- evaluate driver ------------------------------------------------------ */

/*
 * One complete evaluation cycle over text. The memory source must
 * outlive the evaluator, so it lives here as a file static bound at
 * mem_text time. *value_out is zeroed first so an early assertion
 * failure never reports garbage; *errors_out is the error/fatal
 * diagnostic delta across the whole cycle (lexing included).
 */
static MemSource driver_mem;

static void evaluate(const char *text, SC_PpValue *value_out,
                     uint32_t *errors_out)
{
    SC_Interner *in = sc_interner_create();
    SC_PpExpr *expr;
    uint32_t before;

    value_out->value = 0u;
    value_out->is_signed = false;
    value_out->is_valid = false;
    *errors_out = 0u;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    before = test_diag_errors;
    mem_text(&driver_mem, text);
    expr = sc_pp_expr_create(mem_source_pull, &driver_mem,
                             mem_spell, &driver_mem);
    SC_TEST_ASSERT(expr != NULL);
    *value_out = sc_pp_expr_evaluate(expr);
    sc_pp_expr_destroy(expr);
    *errors_out = test_diag_errors - before;
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- integer constants ---------------------------------------------------- */

static void const_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_one(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_decimal(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_octal(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0123", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 83u); /* 1*64 + 2*8 + 3 */
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_hex(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0xFF", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 255u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_binary(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0b101010", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 42u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_suffix_u(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123u", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_suffix_upper_u(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123U", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_suffix_l(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123l", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_suffix_LL(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123LL", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_suffix_ull(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("123ull", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 123u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_digit_separators(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1'000'000", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1000000u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("0xFF'FF", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 65535u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_int64_max(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0x7fffffffffffffff", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0x7FFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void const_uint64_max_unsigned(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("18446744073709551615u", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(!v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- constant errors ------------------------------------------------------ */

static void const_too_large_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Does not fit uintmax_t: diagnosed, invalid, value 0. */
    evaluate("99999999999999999999999", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void const_floating_decimal_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1.5", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void const_floating_exponent_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1e10", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void const_floating_hex_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0x1p+3", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void const_floating_suffix_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1.5f", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- character constants --------------------------------------------------- */

static void char_plain(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'A'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 65u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_escape_newline(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\n'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 10u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_escape_nul(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\0'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_escape_quote(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\''", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 39u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_escape_hex(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\x41'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 65u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_escape_octal(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\101'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 65u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void char_multichar_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The lexer diagnoses multi-character constants; the evaluator
     * sees an error token and reports invalid. */
    evaluate("'ab'", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void char_prefixed_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* u'a' is a PREFIXED character constant: diagnosed (the lexer
     * flags it and the evaluator must reject it in a #if). */
    evaluate("u'a'", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- identifiers and keywords ---------------------------------------------- */

static void identifier_becomes_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* A surviving identifier evaluates as 0 (C23 6.10.1). */
    evaluate("foo", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void defined_identifier_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* `defined` reaching the evaluator is diagnosed: the caller
     * layer must handle it before token delivery. */
    evaluate("defined", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void keyword_true(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("true", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void keyword_false(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("false", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- arithmetic ------------------------------------------------------------ */

static void precedence_mul_over_add(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("2+3*4", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 14u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void left_assoc_sub(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("10-4-3", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 3u); /* (10-4)-3 */
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void left_assoc_div(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("100/10/5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 2u); /* (100/10)/5 */
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void unary_minus_bits(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Signed two's-complement result: -5 has bits 0xFF..FB. */
    evaluate("-5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFBull);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void unary_plus(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("+5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void bitnot_zero_bits(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* ~0 is -1: all bits set. */
    evaluate("~0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void lognot_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("!0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void lognot_value(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("!5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void negate_twice(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("-(-5)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void negate_twice_unsigned(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Modular unsigned arithmetic: -(-5u) is 5. */
    evaluate("-(-5u)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void zero_minus_one_bits(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Signed wraparound by construction: 0-1 is -1. */
    evaluate("0-1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- division and modulo --------------------------------------------------- */

static void div_truncates_toward_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* C division truncates toward zero: -7/2 is -3, not -4. */
    evaluate("-7/2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFDull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void mod_truncates_toward_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The remainder takes the dividend's sign: -7%2 is -1. */
    evaluate("-7%2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void div_negative_divisor(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("7/-2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFDull); /* -3 */
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void mod_negative_divisor(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("7%-2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u); /* dividend's sign */
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void div_by_zero_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("10/0", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void mod_by_zero_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("10%0", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- suppression of unevaluated sides -------------------------------------- */

static void suppress_or_short_circuit(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The right side of || is never evaluated. */
    evaluate("1 || 10/0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_and_short_circuit(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The right side of && is never evaluated. */
    evaluate("0 && 10/0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_ternary_taken(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 ? 2 : 10/0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 2u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_ternary_not_taken(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0 ? 10/0 : 5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_and_in_sum(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("(0 && 1/0) + 7", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 7u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_mixed_operators(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Both suppressed divusions: || right side and the not-taken
     * ternary branch. */
    evaluate("(1 || 1/0) && (0 ? 1/0 : 0)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void suppress_nested(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* A division inside the unevaluated ternary inside the
     * unevaluated && is still suppressed. */
    evaluate("(0 && (1 ? 1/0 : 1)) || 1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void no_suppression_right_side_evaluated(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Left is 1, so the right side of && IS evaluated: broken. */
    evaluate("(1 && 10/0)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- shifts ---------------------------------------------------------------- */

static void shift_left_62(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1<<62", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0x4000000000000000ull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void shift_left_63_bits(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1<<63", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0x8000000000000000ull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void shift_right(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("3>>1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void shift_right_arithmetic(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Arithmetic right shift: -8>>2 is -2. */
    evaluate("-8>>2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFEull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void shift_count_too_large_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The count equals the width: out of the representable range. */
    evaluate("1<<64", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void shift_count_negative_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* A negative count cannot appear literally (the lexer would
     * split it); computed via 0-1. */
    evaluate("1 << (0-1)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void shift_right_count_too_large_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 >> 64", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void shift_negative_left_value(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Documented two's-complement semantics: -1<<1 is -2. */
    evaluate("-1 << 1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFEull);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- comparisons and logical operators -------------------------------------- */

static void compare_signed(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("-1 < 0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void compare_unsigned_conversion(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The classic pitfall: -1 converts to UINTMAX_MAX, so the
     * comparison against 0u is false. */
    evaluate("-1 < 0u", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void compare_ge(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("5 >= 5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void compare_ne(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("2 != 3", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void logical_and_values(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 && 2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void logical_or_false(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0 || 0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void comma_not_an_operator(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* Comma is not a #if operator: diagnosed. */
    evaluate("(1,2)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void assignment_not_an_operator(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* '=' is an unexpected token in a #if expression. */
    evaluate("x = 5", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- conditional operator --------------------------------------------------- */

static void ternary_true_branch(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 ? 2 : 3", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 2u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void ternary_false_branch(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0 ? 2 : 3", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 3u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void ternary_right_assoc_true(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* 1 ? 2 : (0 ? 4 : 5): the true branch wins. */
    evaluate("1 ? 2 : 0 ? 4 : 5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 2u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void ternary_right_assoc_false(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* 0 ? 2 : (0 ? 4 : 5): the else chain yields 5. */
    evaluate("0 ? 2 : 0 ? 4 : 5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void ternary_nested_condition(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* The true branch is itself a conditional: (0 ? 7 : 8) = 8. */
    evaluate("1 ? 0 ? 7 : 8 : 9", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 8u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void ternary_missing_branch_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 ? 2", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void ternary_missing_colon_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* After the true branch the ':' is required, not a value. */
    evaluate("1 ? 2 3", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- parentheses ------------------------------------------------------------- */

static void paren_grouping(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("(2+3)*4", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 20u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void paren_unmatched_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("((2+3)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void paren_empty_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("()", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- syntax errors ------------------------------------------------------------ */

static void empty_expression_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void missing_operand_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("+*", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void two_values_no_operator_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("2 3", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

static void trailing_operator_invalid(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("2+", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(errors > 0u);
}

/* ---- reuse and lifecycle ------------------------------------------------------ */

static void reuse_after_error(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("10/0", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT(errors > 0u);

    /* A fresh cycle right after a diagnosed failure is clean. */
    evaluate("1+1", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 2u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void reuse_after_suppression(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 || 10/0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_valid);

    evaluate("40+2", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 42u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

static void create_destroy_cycles(void)
{
    uint32_t i;

    for (i = 0u; i < 3u; ++i) {
        SC_PpValue v;
        uint32_t errors;

        evaluate("6*7", &v, &errors);
        SC_TEST_ASSERT_EQ_U64(v.value, 42u);
        SC_TEST_ASSERT(v.is_valid);
        SC_TEST_ASSERT_EQ_U64(errors, 0u);
    }
}

static void invalid_value_is_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    /* An invalid result always reports value 0. */
    evaluate("2+", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);

    evaluate("(1,2)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
}

static void create_requires_token_source(void)
{
    /* The engine pulls every token through the source callback; a
     * NULL token source cannot be wired up. */
    SC_TEST_ASSERT(sc_pp_expr_create(NULL, NULL, NULL, NULL) == NULL);
}

/* ---- keywords and boolean primitives --------------------------------------- */

/* Every remaining keyword except true and false evaluates as 0
 * after macro expansion (C23 6.10.1p4); none of them is diagnosed.
 */
static void keywords_evaluate_as_zero(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("int", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("bool", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("sizeof", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* true and false are the two keyword exceptions (1 and 0, type
 * int) and combine through && like ordinary int values. */
static void true_false_keywords(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("true", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("false", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("true && false", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- the C23 constant typing matrix ----------------------------------------- */

/* Hex, octal, and binary constants have the uintmax_t fallback
 * above INT64_MAX even with a signed l suffix; the intmax_t only
 * rule is a decimal rule (review R2 finding 2). */
static void hex_ll_unsigned_fallback(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("0x8000000000000000ll", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0x8000000000000000ull);
    SC_TEST_ASSERT(!v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* A decimal constant above INT64_MAX has no unsigned fallback:
 * without a suffix it is diagnosed exactly once (review R5
 * finding 2). */
static void decimal_no_suffix_overflow_diagnosed(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("18446744073709551615", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);
}

/* The l and ll suffixes do not give a decimal constant the
 * unsigned fallback either: both shapes are diagnosed once. */
static void decimal_ll_overflow_diagnosed(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("9223372036854775808LL", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);

    evaluate("18446744073709551615L", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);
}

/* The C23 suffix grammar: at most one u/U before or after one case
 * consistent l run. Every accepted shape is valid with its exact
 * signedness; interleaved spellings are rejected once each. */
static void suffix_grammar_shapes(void)
{
    static const char *const valid_unsigned[] = {
        "1llu", "1ull", "1lu", "1ul", "1LLU", "1u"
    };
    static const char *const valid_signed[] = { "1l", "1ll" };
    static const char *const invalid[] = { "1lul", "1lLu" };
    size_t i;

    for (i = 0u; i < sizeof(valid_unsigned) /
                        sizeof(valid_unsigned[0]); ++i) {
        SC_PpValue v;
        uint32_t errors;

        evaluate(valid_unsigned[i], &v, &errors);
        SC_TEST_ASSERT_EQ_U64(v.value, 1u);
        SC_TEST_ASSERT(!v.is_signed);
        SC_TEST_ASSERT(v.is_valid);
        SC_TEST_ASSERT_EQ_U64(errors, 0u);
    }
    for (i = 0u; i < sizeof(valid_signed) /
                        sizeof(valid_signed[0]); ++i) {
        SC_PpValue v;
        uint32_t errors;

        evaluate(valid_signed[i], &v, &errors);
        SC_TEST_ASSERT_EQ_U64(v.value, 1u);
        SC_TEST_ASSERT(v.is_signed);
        SC_TEST_ASSERT(v.is_valid);
        SC_TEST_ASSERT_EQ_U64(errors, 0u);
    }
    for (i = 0u; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        SC_PpValue v;
        uint32_t errors;

        evaluate(invalid[i], &v, &errors);
        SC_TEST_ASSERT(!v.is_valid);
        SC_TEST_ASSERT_EQ_U64(v.value, 0u);
        SC_TEST_ASSERT_EQ_U64(errors, 1u);
    }
}

/* A plain character constant above 127 has the (int)(signed char)
 * value of the initial target: the high bit byte is the two's
 * complement bits of a negative int, still typed signed. */
static void char_high_bit_signed(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("'\\xff'", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0xFFFFFFFFFFFFFFFFull);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- suppression edge cases --------------------------------------------------- */

/* The taken middle of a conditional IS evaluated: a division by
 * zero there is diagnosed; only the not taken side is suppressed. */
static void evaluated_middle_ternary_errors(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("1 ? 1/0 : 2", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);

    evaluate("0 ? 1/0 : 5", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 5u);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* Unary operators apply to the suppressed && result like any
 * value: the suppressed division by zero never surfaces. */
static void unary_on_suppressed_values(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("!(0 && 10/0)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("-(0 && 10/0)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- workspace growth and instance reuse ------------------------------------ */

/* Deep nesting grows the operator stack past its initial 16 entry
 * capacity, a long additive chain exercises the left associative
 * reduction loop, and the SAME evaluator instance then evaluates
 * further expressions (the arena reset between evaluations). */
static void deep_nesting_grows_stacks(void)
{
    char parens[2u * 80u + 2u];
    char sum[2u * 120u];
    SC_PpValue v_deep;
    SC_PpValue v_chain;
    SC_PpValue v_reuse;
    SC_Interner *in;
    SC_PpExpr *expr;
    uint32_t before;
    size_t i;
    size_t used = 0u;

    for (i = 0u; i < 80u; ++i) {
        parens[used++] = '(';
    }
    parens[used++] = '7';
    for (i = 0u; i < 80u; ++i) {
        parens[used++] = ')';
    }
    parens[used] = '\0';
    SC_TEST_ASSERT_EQ_U64(used, 161u);

    used = 0u;
    for (i = 0u; i < 120u; ++i) {
        if (i != 0u) {
            sum[used++] = '+';
        }
        sum[used++] = '1';
    }
    sum[used] = '\0';
    SC_TEST_ASSERT_EQ_U64(used, 239u);

    before = test_diag_errors;
    in = sc_interner_create();
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    mem_text(&driver_mem, parens);
    expr = sc_pp_expr_create(mem_source_pull, &driver_mem,
                             mem_spell, &driver_mem);
    SC_TEST_ASSERT(expr != NULL);
    v_deep = sc_pp_expr_evaluate(expr);

    mem_text(&driver_mem, sum);
    v_chain = sc_pp_expr_evaluate(expr);

    mem_text(&driver_mem, "2+3");
    v_reuse = sc_pp_expr_evaluate(expr);

    sc_pp_expr_destroy(expr);
    sc_interner_destroy(in);
    test_interner = NULL;

    SC_TEST_ASSERT_EQ_U64(v_deep.value, 7u);
    SC_TEST_ASSERT(v_deep.is_valid);
    SC_TEST_ASSERT_EQ_U64(v_chain.value, 120u);
    SC_TEST_ASSERT(v_chain.is_valid);
    SC_TEST_ASSERT_EQ_U64(v_reuse.value, 5u);
    SC_TEST_ASSERT(v_reuse.is_valid);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors - before, 0u);
}

/* ---- result typing ------------------------------------------------------------ */

/* Comparison results are int (signed) even when the operands
 * converted to unsigned; bitwise results follow the operands. The
 * signedness of every result is pinned exactly. */
static void comparison_typing_is_signed(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("(1 < 2)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("(1u < 2)", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 1u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("1u & 0", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT(!v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);

    evaluate("-1 & 0xff", &v, &errors);
    SC_TEST_ASSERT_EQ_U64(v.value, 255u);
    SC_TEST_ASSERT(v.is_signed);
    SC_TEST_ASSERT(v.is_valid);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- operator and diagnostic coverage ----------------------------------------- */

/* The bitwise, equality, and relational operators no earlier test
 * reaches (review R4 finding 3), including the bits equality of a
 * signed negative value against the hex unsigned fallback. */
static void missing_operators_coverage(void)
{
    static const char *const texts[] = {
        "6 & 3",           "-1 & 0xff", "6 | 9",        "6 ^ 5",
        "1 <= 1",          "2 > 3",     "2 == 2",       "2 != 2",
        "5 <= 4",          "-1 == 0xffffffffffffffff"
    };
    static const uint64_t values[] = {
        2u, 255u, 15u, 3u, 1u, 0u, 1u, 0u, 0u, 1u
    };
    size_t i;

    for (i = 0u; i < sizeof(texts) / sizeof(texts[0]); ++i) {
        SC_PpValue v;
        uint32_t errors;

        evaluate(texts[i], &v, &errors);
        SC_TEST_ASSERT_EQ_U64(v.value, values[i]);
        SC_TEST_ASSERT(v.is_signed);
        SC_TEST_ASSERT(v.is_valid);
        SC_TEST_ASSERT_EQ_U64(errors, 0u);
    }
}

/* Three structurally different failures; each emits EXACTLY one
 * diagnostic (the double emission regression guard). */
static void exact_diagnostic_counts(void)
{
    SC_PpValue v;
    uint32_t errors;

    evaluate("defined", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);

    evaluate("2 3", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);

    evaluate("((2+3)", &v, &errors);
    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 1u);
}

/* ---- token source failures ------------------------------------------------------- */

/* A memory source wrapper that answers a fixed number of pulls and
 * then reports a resource failure (the SC_PpValue contract has no
 * status field, so the evaluator must abort silently). */
typedef struct {
    MemSource mem;
    size_t ok_pulls; /* pulls answered before the failure */
} FailSource;

static FailSource driver_fail;

static SC_Status fail_after_pull(void *user, SC_Token *out)
{
    FailSource *src = (FailSource *)user;

    if (src->ok_pulls == 0u) {
        return SC_OUT_OF_MEMORY;
    }
    src->ok_pulls--;
    return mem_source_pull(&src->mem, out);
}

/* A token source that returns SC_OUT_OF_MEMORY mid stream aborts
 * the evaluation without any diagnostic: invalid result, value 0,
 * and an error delta of exactly zero. */
static void non_ok_source_status_aborts_silently(void)
{
    SC_Interner *in = sc_interner_create();
    SC_PpExpr *expr;
    SC_PpValue v;
    uint32_t before;
    uint32_t errors;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    before = test_diag_errors;
    mem_text(&driver_fail.mem, "1+2");
    driver_fail.ok_pulls = 2u; /* "1", "+", then the failure */
    expr = sc_pp_expr_create(fail_after_pull, &driver_fail,
                             mem_spell, &driver_fail.mem);
    SC_TEST_ASSERT(expr != NULL);
    v = sc_pp_expr_evaluate(expr);
    sc_pp_expr_destroy(expr);
    errors = test_diag_errors - before;
    sc_interner_destroy(in);
    test_interner = NULL;

    SC_TEST_ASSERT(!v.is_valid);
    SC_TEST_ASSERT_EQ_U64(v.value, 0u);
    SC_TEST_ASSERT_EQ_U64(errors, 0u);
}

/* ---- suite ------------------------------------------------------------------ */

const SC_Test sc_pp_expr_test_table[] = {
    { "pp_expr/suite_setup", pp_expr_suite_setup },
    { "pp_expr/const_zero", const_zero },
    { "pp_expr/const_one", const_one },
    { "pp_expr/const_decimal", const_decimal },
    { "pp_expr/const_octal", const_octal },
    { "pp_expr/const_hex", const_hex },
    { "pp_expr/const_binary", const_binary },
    { "pp_expr/const_suffix_u", const_suffix_u },
    { "pp_expr/const_suffix_upper_u", const_suffix_upper_u },
    { "pp_expr/const_suffix_l", const_suffix_l },
    { "pp_expr/const_suffix_LL", const_suffix_LL },
    { "pp_expr/const_suffix_ull", const_suffix_ull },
    { "pp_expr/const_digit_separators", const_digit_separators },
    { "pp_expr/const_int64_max", const_int64_max },
    { "pp_expr/const_uint64_max_unsigned", const_uint64_max_unsigned },
    { "pp_expr/const_too_large_invalid", const_too_large_invalid },
    { "pp_expr/const_floating_decimal_invalid",
      const_floating_decimal_invalid },
    { "pp_expr/const_floating_exponent_invalid",
      const_floating_exponent_invalid },
    { "pp_expr/const_floating_hex_invalid", const_floating_hex_invalid },
    { "pp_expr/const_floating_suffix_invalid",
      const_floating_suffix_invalid },
    { "pp_expr/char_plain", char_plain },
    { "pp_expr/char_escape_newline", char_escape_newline },
    { "pp_expr/char_escape_nul", char_escape_nul },
    { "pp_expr/char_escape_quote", char_escape_quote },
    { "pp_expr/char_escape_hex", char_escape_hex },
    { "pp_expr/char_escape_octal", char_escape_octal },
    { "pp_expr/char_multichar_invalid", char_multichar_invalid },
    { "pp_expr/char_prefixed_invalid", char_prefixed_invalid },
    { "pp_expr/identifier_becomes_zero", identifier_becomes_zero },
    { "pp_expr/defined_identifier_invalid", defined_identifier_invalid },
    { "pp_expr/keyword_true", keyword_true },
    { "pp_expr/keyword_false", keyword_false },
    { "pp_expr/precedence_mul_over_add", precedence_mul_over_add },
    { "pp_expr/left_assoc_sub", left_assoc_sub },
    { "pp_expr/left_assoc_div", left_assoc_div },
    { "pp_expr/unary_minus_bits", unary_minus_bits },
    { "pp_expr/unary_plus", unary_plus },
    { "pp_expr/bitnot_zero_bits", bitnot_zero_bits },
    { "pp_expr/lognot_zero", lognot_zero },
    { "pp_expr/lognot_value", lognot_value },
    { "pp_expr/negate_twice", negate_twice },
    { "pp_expr/negate_twice_unsigned", negate_twice_unsigned },
    { "pp_expr/zero_minus_one_bits", zero_minus_one_bits },
    { "pp_expr/div_truncates_toward_zero", div_truncates_toward_zero },
    { "pp_expr/mod_truncates_toward_zero", mod_truncates_toward_zero },
    { "pp_expr/div_negative_divisor", div_negative_divisor },
    { "pp_expr/mod_negative_divisor", mod_negative_divisor },
    { "pp_expr/div_by_zero_invalid", div_by_zero_invalid },
    { "pp_expr/mod_by_zero_invalid", mod_by_zero_invalid },
    { "pp_expr/suppress_or_short_circuit", suppress_or_short_circuit },
    { "pp_expr/suppress_and_short_circuit", suppress_and_short_circuit },
    { "pp_expr/suppress_ternary_taken", suppress_ternary_taken },
    { "pp_expr/suppress_ternary_not_taken", suppress_ternary_not_taken },
    { "pp_expr/suppress_and_in_sum", suppress_and_in_sum },
    { "pp_expr/suppress_mixed_operators", suppress_mixed_operators },
    { "pp_expr/suppress_nested", suppress_nested },
    { "pp_expr/no_suppression_right_side_evaluated",
      no_suppression_right_side_evaluated },
    { "pp_expr/shift_left_62", shift_left_62 },
    { "pp_expr/shift_left_63_bits", shift_left_63_bits },
    { "pp_expr/shift_right", shift_right },
    { "pp_expr/shift_right_arithmetic", shift_right_arithmetic },
    { "pp_expr/shift_count_too_large_invalid",
      shift_count_too_large_invalid },
    { "pp_expr/shift_count_negative_invalid",
      shift_count_negative_invalid },
    { "pp_expr/shift_right_count_too_large_invalid",
      shift_right_count_too_large_invalid },
    { "pp_expr/shift_negative_left_value", shift_negative_left_value },
    { "pp_expr/compare_signed", compare_signed },
    { "pp_expr/compare_unsigned_conversion", compare_unsigned_conversion },
    { "pp_expr/compare_ge", compare_ge },
    { "pp_expr/compare_ne", compare_ne },
    { "pp_expr/logical_and_values", logical_and_values },
    { "pp_expr/logical_or_false", logical_or_false },
    { "pp_expr/comma_not_an_operator", comma_not_an_operator },
    { "pp_expr/assignment_not_an_operator", assignment_not_an_operator },
    { "pp_expr/ternary_true_branch", ternary_true_branch },
    { "pp_expr/ternary_false_branch", ternary_false_branch },
    { "pp_expr/ternary_right_assoc_true", ternary_right_assoc_true },
    { "pp_expr/ternary_right_assoc_false", ternary_right_assoc_false },
    { "pp_expr/ternary_nested_condition", ternary_nested_condition },
    { "pp_expr/ternary_missing_branch_invalid",
      ternary_missing_branch_invalid },
    { "pp_expr/ternary_missing_colon_invalid",
      ternary_missing_colon_invalid },
    { "pp_expr/paren_grouping", paren_grouping },
    { "pp_expr/paren_unmatched_invalid", paren_unmatched_invalid },
    { "pp_expr/paren_empty_invalid", paren_empty_invalid },
    { "pp_expr/empty_expression_invalid", empty_expression_invalid },
    { "pp_expr/missing_operand_invalid", missing_operand_invalid },
    { "pp_expr/two_values_no_operator_invalid",
      two_values_no_operator_invalid },
    { "pp_expr/trailing_operator_invalid", trailing_operator_invalid },
    { "pp_expr/reuse_after_error", reuse_after_error },
    { "pp_expr/reuse_after_suppression", reuse_after_suppression },
    { "pp_expr/create_destroy_cycles", create_destroy_cycles },
    { "pp_expr/invalid_value_is_zero", invalid_value_is_zero },
    { "pp_expr/create_requires_token_source", create_requires_token_source },
    { "pp_expr/keywords_evaluate_as_zero", keywords_evaluate_as_zero },
    { "pp_expr/true_false_keywords", true_false_keywords },
    { "pp_expr/hex_ll_unsigned_fallback", hex_ll_unsigned_fallback },
    { "pp_expr/decimal_no_suffix_overflow_diagnosed",
      decimal_no_suffix_overflow_diagnosed },
    { "pp_expr/decimal_ll_overflow_diagnosed",
      decimal_ll_overflow_diagnosed },
    { "pp_expr/suffix_grammar_shapes", suffix_grammar_shapes },
    { "pp_expr/evaluated_middle_ternary_errors",
      evaluated_middle_ternary_errors },
    { "pp_expr/unary_on_suppressed_values", unary_on_suppressed_values },
    { "pp_expr/deep_nesting_grows_stacks", deep_nesting_grows_stacks },
    { "pp_expr/comparison_typing_is_signed", comparison_typing_is_signed },
    { "pp_expr/char_high_bit_signed", char_high_bit_signed },
    { "pp_expr/missing_operators_coverage", missing_operators_coverage },
    { "pp_expr/exact_diagnostic_counts", exact_diagnostic_counts },
    { "pp_expr/non_ok_source_status_aborts_silently",
      non_ok_source_status_aborts_silently },
};

const size_t sc_pp_expr_test_table_count =
    sizeof(sc_pp_expr_test_table) / sizeof(sc_pp_expr_test_table[0]);
