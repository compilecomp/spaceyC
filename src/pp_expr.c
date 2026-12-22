#include "pp_expr.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"
#include "scstd/string.h"
#include "source.h"

#include <stddef.h>
/*
 * Preprocessing integer expression evaluator (design section 2.2
 * "Preprocessor integer expressions", design section 3.6 nesting;
 * C23 6.10.1, 6.4.4.1, 6.4.4.4; milestone M2).
 *
 * Scope: evaluates one #if/#elif controlling expression from a
 * pulled stream of fully macro expanded preprocessing tokens. The
 * caller layer resolves the `defined` operator before token
 * delivery; an identifier spelled "defined" that still reaches
 * this evaluator is diagnosed. The spell resolver supplies the
 * bytes of pp number, character constant, and identifier tokens.
 * Views are borrowed and consumed before the next token pull.
 *
 * ===================== INSTANCE AND ARENA MODEL ======================
 *
 * Single instance module (the codebase pattern): the handle is a
 * cast pointer to module static state, and create while live
 * releases the previous state first, mirroring the interner. The
 * instance owns one SC_Arena workspace and caches the process-wide
 * source manager singleton at create time (sc_source_create returns
 * the existing manager), which locates diagnostics (below).
 * sc_pp_expr_evaluate resets
 * that arena at entry, so nothing survives between evaluations
 * except the arena's retained block chain. The operand and
 * operator stacks are arena arrays grown by doubling with checked
 * arithmetic; a dead array stays in the arena until the next
 * reset, bounded by the doubling series (the documented interner
 * entry growth decision). The two stacks coexist for the whole
 * evaluation, so they cannot overlay each other.
 *
 * ===================== VALUE MODEL ===================================
 *
 * Every value is (uint64_t bits, is_signed, evaluated):
 *   - bits: the two's complement representation of the value.
 *   - is_signed: the C23 pp type flag (intmax_t or uintmax_t).
 *   - evaluated: false when the value was produced inside an
 *     unevaluated region (the inhibit mechanism below).
 * All arithmetic runs on uint64_t with an explicit signed
 * interpretation. Host signed overflow is never used; negative
 * values are the two's complement bit patterns.
 *
 * ===================== ALGORITHM =====================================
 *
 * Iterative precedence climbing over two explicit stacks (no host
 * recursion, no depth ceiling; ACS 24.1, design 3.6):
 *   - values: the SC_PpNum operand stack.
 *   - ops: the SC_PpOp operator stack (precedence table
 *     sc_pp_op_prec; higher binds tighter; every binary operator
 *     is left associative, the conditional operator is right
 *     associative).
 *
 * The parser state is one flag, await_operand: true when the next
 * token must begin an operand (a primary, a prefix operator, or a
 * grouping parenthesis). It is true at entry, stays true across
 * prefix operators and '(' pushes, and becomes false exactly when
 * a primary value or a closed group completes an operand.
 * Invariants:
 *   V1: await_operand == false implies the value stack holds at
 *       least one complete operand at its top.
 *   V2: every loop below either returns, breaks, or strictly
 *       decreases the operator count, so every loop terminates.
 *
 * Token handling:
 *   Primary tokens (pp number, char constant, identifier, true,
 *   false, and every other keyword, which is 0 per C23 6.10.1p4)
 *   are rejected when await_operand is false ("unexpected
 *   token in preprocessor expression"); otherwise the value is
 *   pushed with evaluated = (inhibit == 0).
 *
 *   '(' is pushed as an LPAREN marker in operand position only; in
 *   operator position it is diagnosed (casts and calls do not
 *   exist in pp expressions).
 *
 *   Prefix '+', '-', '~', '!' are pushed with unary precedence 12;
 *   the reduce loops pop them once their operand is complete.
 *
 *   A binary operator reduces while the stack top is reducible and
 *   prec(top) >= prec(new) (left associativity), then pushes. Before
 *   pushing && or ||, the completed left operand decides whether
 *   the right side is unevaluated (inhibit rules R1 and R2).
 *
 *   '?' reduces while the top has precedence greater than the
 *   conditional's precedence (only binary and unary tops; a pending
 *   conditional is never reduced here), then pushes a conditional
 *   entry with the control operand's bits and evaluated flag
 *   snapshotted. The control value itself stays on the operand
 *   stack for the final reduction.
 *
 *   ':' reduces while the top is a binary operator, a unary
 *   operator, or a conditional awaiting its third operand. An
 *   awaiting third conditional is complete here because ':'
 *   never extends an expression. The loop stops at the innermost
 *   conditional awaiting its middle; that entry then transitions
 *   to awaiting third. A stray ':' (empty stack or '(' on top) is
 *   diagnosed.
 *
 *   ')' reduces like ':' but stops at an LPAREN marker and pops it
 *   (grouping). An awaiting middle conditional found instead of an
 *   LPAREN is "missing ':'"; no marker at all is "unexpected ')'".
 *
 *   EOF with await_operand true means the expression is empty
 *   ("expected expression" when nothing was parsed at all) or
 *   truncated ("unexpected token in preprocessor expression").
 *   Otherwise everything reduces; an LPAREN left on the stack is
 *   "missing ')'" and an awaiting middle conditional is "missing
 *   ':'". Exactly one value must remain; it is the result.
 *
 * This yields C precedence: conditional < || < && < | < ^ < & <
 * equality < relational < shifts < additive < multiplicative <
 * unary. Right associative conditionals follow from the rules
 * because a new '?' never reduces an awaiting conditional and a
 * ':' reduces awaiting third conditionals first:
 *   a ? b : c ? d : e  ==  a ? b : (c ? d : e)
 *   a ? b ? c : d : e ==  a ? (b ? c : d) : e
 *
 * ===================== INHIBIT MECHANISM =============================
 *
 * C23 conditional inclusion evaluates only the taken sides of &&,
 * ||, and ?:; a division by zero or a bad shift inside an
 * unevaluated side is suppressed (established implementation
 * behavior; the pp_expr.h contract documents this model).
 * Mechanism:
 *   - inhibit: a size_t counter; a value pushed while it is
 *     nonzero gets evaluated = false ("flagged").
 *   - hold: a per entry flag meaning "this entry incremented
 *     inhibit and must decrement it exactly once". A region opened
 *     by an entry is closed by that same entry when it reduces or,
 *     for the conditional middle, at its ':' transition.
 *
 * Region rules (C below is a complete control operand value):
 *   R1 '&&' push: hold = C.evaluated && C.bits == 0
 *      (left false, so the right side is unevaluated).
 *   R2 '||' push: hold = C.evaluated && C.bits != 0
 *      (left true, so the right side is unevaluated).
 *   R3 '?' push: hold = C.evaluated && C.bits == 0
 *      (control false, so the middle is unevaluated). At ':' the
 *      middle hold is released and hold =
 *      C.evaluated && C.bits != 0 is installed for the third
 *      region.
 *   R4 A flagged control opens no region: an outer region already
 *      covers everything it contains, so every hold stays paired
 *      with exactly one decrement.
 *   R5 A reduction releases the entry's hold (one decrement) and
 *      produces one result value:
 *      unary:   result flag = operand flag.
 *      binary:  result flag = left && right (equal for arithmetic
 *               and bitwise operators by I1); && and || override
 *               it to left.evaluated, because the result is as
 *               evaluated as the controlling operand even when
 *               the other operand is flagged.
 *      ternary: result flag = control flag snapshot; the value
 *               comes from the taken branch, and the type is
 *               unsigned when either branch type is unsigned.
 *   R6 Only &&, ||, and ?: entries hold regions; LPAREN and unary
 *      entries never hold.
 *
 * Invariants (the correctness argument the tests encode):
 *   I1 Both operands of an arithmetic or bitwise binary operator
 *      carry the same flag. A region cannot open or close inside
 *      an incomplete binary operator: a holder is pushed only
 *      after every tighter binding operator to its left has been
 *      reduced, and only operators inside the region reduce
 *      before the holder.
 *   I2 When a conditional reduces, the taken branch is evaluated
 *      whenever the control is evaluated (R3 makes exactly the
 *      taken side unheld); when the control is flagged both
 *      branches are flagged. A flagged value can therefore flow
 *      only to a flagged consumer or to the &&, ||, or ?: holder
 *      that closes its region, which decides from the evaluated
 *      side. Suppressed garbage never reaches an evaluated result.
 *   I3 The inhibit counter is bounded by the operator count (each
 *      entry holds at most one increment), and every increment is
 *      paired with exactly one decrement at the entry's own
 *      reduction or ':' transition.
 *   I4 Range checks (division by zero, remainder by zero, shift
 *      count outside 0..63) fire only when the involved operand
 *      values are evaluated; a suppressed check yields the value
 *      0, which I2 discards. Syntax and constant conversion
 *      diagnostics (floating constant, too large, invalid
 *      spelling, defined after expansion) fire unconditionally,
 *      because they are conversion rules, not evaluation rules.
 *
 * Required examples: 1 || 10/0 -> 1 valid; 0 && 10/0 -> 0 valid;
 * 1 ? 2 : 10/0 -> 2 valid; 0 ? 10/0 : 5 -> 5 valid;
 * (0 && 1/0) + 7 -> 7 valid; plain 10/0 is an error.
 *
 * ===================== C23 SEMANTICS =================================
 *
 * Integer constants (pp number spellings): decimal, octal (leading
 * 0), hexadecimal (0x/0X), binary (0b/0B), C23 digit separators
 * (') only between digits, and the C23 suffix shapes u, ul, ull, l,
 * lu, ll, llu (the l's are case consistent; the u/U stands before
 * the whole l run or after it, never between l's, so spellings
 * like "1lul" are rejected). A spelling that is not a valid
 * integer constant but contains '.', a valid exponent part (e/E
 * for decimal, p/P behind a 0x/0b prefix), or a trailing f/F is
 * diagnosed as a floating constant; anything else is an invalid
 * integer constant. Type selection per C23 6.10.1, where decimal
 * and hex/octal/binary differ in the unsigned fallback:
 *   decimal, no suffix or l/L/ll/LL: intmax_t; a value above
 *     INT64_MAX is "too large" (decimal has NO unsigned fallback);
 *   decimal, u/U (with or without l/ll): uintmax_t;
 *   hex/octal/binary, no suffix or l/L/ll/LL: intmax_t when the
 *     value fits, else uintmax_t (the intmax_t rule above is a
 *     decimal only rule; 0x8000000000000000ll is a valid uintmax_t
 *     constant);
 *   hex/octal/binary, u/U (with or without l/ll): uintmax_t.
 * A value that does not fit uint64_t is "too large" for every
 * radix and suffix.
 *
 * Character constants: single characters and the escapes \n \t \r
 * \a \b \f \v \\ \' \" \? \O (octal, up to three digits), and \xHH.
 * The byte value is (int)(signed char)c on the initial target
 * (plain char is signed, CHAR_BIT is 8, design section 1.3); the
 * type is int (signed). Empty, multi character, and malformed
 * constants are diagnosed; prefixed constants are diagnosed as
 * unsupported.
 *
 * Identifiers and keywords that survive macro expansion evaluate to
 * 0 (C23 6.10.1p4), type int (signed); an identifier spelled
 * "defined" is diagnosed. The true and false keywords are C23
 * keywords and evaluate to 1 and 0 (signed).
 *
 * Usual arithmetic conversions: when either operand of a binary
 * arithmetic, bitwise, or comparison operator is unsigned, both
 * are treated as unsigned; comparisons then compare unsigned, so
 * -1 < 0u is 0. &&, ||, and ! yield int 1/0. The conditional
 * result type is unsigned when either branch type is unsigned.
 *
 * Division and remainder truncate toward zero (-7/2 == -3,
 * -7%2 == -1, 7%-2 == 1); the remainder takes the dividend's sign.
 * A zero divisor on an evaluated side is an error.
 *
 * Shifts: the left operand converts per the usual arithmetic
 * conversions; on an evaluated side the count must lie in 0..63 (a
 * negative or oversized count is a hard error, not a masked shift;
 * on an unevaluated side it is suppressed). Right shift of a
 * negative signed value is arithmetic: the documented
 * implementation defined choice is sign extension. Left shift of
 * a negative value uses the C23 defined two's complement wrap
 * semantics (documented).
 *
 * ===================== DIAGNOSTICS ===================================
 *
 * Every diagnostic below is SC_DIAG_ERROR. The failing token's
 * location is resolved through the process-wide source manager
 * singleton cached at create time (design section 4.10: identify
 * the source file and location where available): sc_source_locate
 * turns the token's (file_id, offset) into (line, column). When
 * locate fails (synthetic tokens such as the `defined` results or
 * macro owned spellings, unmapped file ids) the zeroed location is
 * emitted instead. Failures tied to a token use that token;
 * reduction range checks use the operator entry's recorded origin
 * token; failures tied to no token at all (stack growth) use the
 * most recent real token (the end of expression sentinel repeats
 * a synthetic zero offset and never becomes the location):
 *   "expected expression"
 *   "unexpected token in preprocessor expression"
 *   "floating constant in preprocessor expression"
 *   "integer constant is too large"
 *   "invalid integer constant in preprocessor expression"
 *   "invalid character constant in preprocessor expression"
 *   "prefixed character constant is not supported"
 *   "defined operator appears after macro expansion"
 *   "division by zero in preprocessor expression"
 *   "shift count out of range in preprocessor expression"
 *   "unexpected ')' in preprocessor expression"
 *   "missing ')' in preprocessor expression"
 *   "missing ':' in preprocessor expression"
 * A resource failure (arena growth failure or a non SC_OK token
 * source status) aborts with is_valid false and no diagnostic,
 * because the SC_PpValue contract carries no status field.
 *
 * ===================== COMPLEXITY ====================================
 *
 * Time is O(tokens): each token is pulled once and each reduction
 * pops one operator. Space is the two stacks, proportional to the
 * expression's nesting depth and grown by checked doubling; no
 * depth ceiling exists (design 3.6). No stdio, no malloc family, no
 * VLA, no recursion, no strtol family. Every loop is bounded by an
 * explicit invariant, and all size arithmetic is checked.
 */

/* ---- operator kinds and precedence ------------------------------------ */

enum {
    SC_PPOP_LPAREN = 0,  /* grouping marker; never reduced */
    SC_PPOP_TERNARY,     /* the '?' entry; phase in ternary_state */
    SC_PPOP_LOR,         /* || */
    SC_PPOP_LAND,        /* && */
    SC_PPOP_BOR,         /* | */
    SC_PPOP_BXOR,        /* ^ */
    SC_PPOP_BAND,        /* & */
    SC_PPOP_EQ,          /* == */
    SC_PPOP_NE,          /* != */
    SC_PPOP_LT,          /* < */
    SC_PPOP_GT,          /* > */
    SC_PPOP_LE,          /* <= */
    SC_PPOP_GE,          /* >= */
    SC_PPOP_SHL,         /* << */
    SC_PPOP_SHR,         /* >> */
    SC_PPOP_ADD,         /* + */
    SC_PPOP_SUB,         /* - */
    SC_PPOP_MUL,         /* * */
    SC_PPOP_DIV,         /* / */
    SC_PPOP_MOD,         /* % */
    SC_PPOP_UNARY_NOT,   /* ! */
    SC_PPOP_UNARY_COMPL, /* ~ */
    SC_PPOP_UNARY_MINUS, /* unary - */
    SC_PPOP_UNARY_PLUS,  /* unary + (C23) */
    SC_PPOP_KIND_COUNT
};

/*
 * Precedence per operator kind; higher binds tighter. The
 * conditional is the loosest operator (1), LPAREN is 0 so every
 * reduce loop stops at it. Unary operators (12) outrank every
 * binary operator, so an incoming binary operator always completes
 * a pending unary operator first.
 */
static const uint8_t sc_pp_op_prec[SC_PPOP_KIND_COUNT] = {
    [SC_PPOP_LPAREN] = 0u,
    [SC_PPOP_TERNARY] = 1u,
    [SC_PPOP_LOR] = 2u,
    [SC_PPOP_LAND] = 3u,
    [SC_PPOP_BOR] = 4u,
    [SC_PPOP_BXOR] = 5u,
    [SC_PPOP_BAND] = 6u,
    [SC_PPOP_EQ] = 7u,
    [SC_PPOP_NE] = 7u,
    [SC_PPOP_LT] = 8u,
    [SC_PPOP_GT] = 8u,
    [SC_PPOP_LE] = 8u,
    [SC_PPOP_GE] = 8u,
    [SC_PPOP_SHL] = 9u,
    [SC_PPOP_SHR] = 9u,
    [SC_PPOP_ADD] = 10u,
    [SC_PPOP_SUB] = 10u,
    [SC_PPOP_MUL] = 11u,
    [SC_PPOP_DIV] = 11u,
    [SC_PPOP_MOD] = 11u,
    [SC_PPOP_UNARY_NOT] = 12u,
    [SC_PPOP_UNARY_COMPL] = 12u,
    [SC_PPOP_UNARY_MINUS] = 12u,
    [SC_PPOP_UNARY_PLUS] = 12u
};

/* Conditional entry phases. */
#define SC_PP_TERNARY_MIDDLE ((uint8_t)0u) /* middle operand expected */
#define SC_PP_TERNARY_THIRD  ((uint8_t)1u) /* third operand expected */

/* Initial stack capacities. Workspace hints, not limits (ACS 15.3). */
#define SC_PP_VALUES_INITIAL 16u
#define SC_PP_OPS_INITIAL    16u

/* ---- records ----------------------------------------------------------- */

/*
 * Operator stack entry. Members ordered largest alignment first
 * (ACS 18.2). control_bits and control_evaluated snapshot the
 * conditional's control operand at '?' time; op_file_id and
 * op_offset record the origin token of the operator (the located
 * source of reduction range check diagnostics); the other kinds
 * leave control_bits and control_evaluated zero.
 */
typedef struct {
    uint64_t control_bits;
    uint64_t op_offset;
    uint32_t op_file_id;
    uint8_t kind;
    uint8_t ternary_state;
    bool hold;
    bool control_evaluated;
} SC_PpOp;

/* Operand stack entry; one pp value (value model above). */
typedef struct {
    uint64_t bits;
    bool is_signed;
    bool evaluated;
} SC_PpNum;

/*
 * Module instance state. Members ordered largest alignment first
 * (ACS 18.2). The stacks and the per evaluation scalars are reset
 * at every sc_pp_expr_evaluate entry; sources persists for the
 * instance lifetime (create caches the manager singleton), and
 * (cur_file_id, cur_offset) hold the most recent real token for
 * failures not tied to one.
 */
typedef struct SC_PpExprState {
    SC_PpTokenSource source;
    void *source_user;
    SC_PpSpellingFn spell;
    void *spell_user;
    SC_SourceManager *sources;
    SC_Arena arena;
    SC_PpNum *values;
    SC_PpOp *ops;
    uint64_t cur_offset;
    size_t value_count;
    size_t value_capacity;
    size_t op_count;
    size_t op_capacity;
    size_t inhibit;
    uint32_t cur_file_id;
    bool await_operand;
    bool failed;
    bool live;
} SC_PpExprState;

static SC_PpExprState sc_pp_expr_instance;

/* ---- failures and diagnostics ------------------------------------------ */

/*
 * Emits one short literal diagnostic at (file_id, offset) and
 * marks the run failed. The location is resolved through the
 * process-wide source manager singleton cached at create time;
 * when locate fails (synthetic tokens, unmapped ids) the zeroed
 * location is emitted instead (design section 4.10).
 */
static void sc_pp_fail_loc(SC_PpExprState *st, uint32_t file_id,
                           uint64_t offset, const char *text,
                           size_t length)
{
    SC_SourceLocation location;
    SC_String message;
    uint32_t line = 0u;
    uint32_t column = 0u;

    location.file_id = 0u;
    location.line = 0u;
    location.column = 0u;
    if (st->sources != NULL &&
        sc_source_locate(st->sources, file_id, offset,
                         &line, &column) == SC_OK) {
        location.file_id = file_id;
        location.line = line;
        location.column = column;
    }
    message.data = text;
    message.length = length;
    sc_diag_emit(SC_DIAG_ERROR, location, message);
    st->failed = true;
}

/* Failure at the most recently pulled real token: every failure
 * path not tied to a more specific token (the end of expression
 * sentinel repeats a synthetic zero offset and never becomes the
 * location). */
#define SC_PP_FAIL(st, literal)                                             \
    sc_pp_fail_loc((st), (st)->cur_file_id, (st)->cur_offset, (literal),    \
                   sizeof(literal) - 1u)

/* Failure at one operator entry's recorded origin token: the
 * range checks inside reductions (the operands are already
 * consumed, so the operator's own spelling is the located
 * source of the error). */
#define SC_PP_FAIL_OP(st, op, literal)                                      \
    sc_pp_fail_loc((st), (op)->op_file_id, (op)->op_offset, (literal),      \
                   sizeof(literal) - 1u)

/* The value returned after every failure (value 0, signed, invalid). */
static SC_PpValue sc_pp_invalid_value(void)
{
    SC_PpValue result;

    result.value = 0u;
    result.is_signed = true;
    result.is_valid = false;
    return result;
}

/* ---- two's complement helpers (no host signed arithmetic) -------------- */

/* True when the bit pattern represents a negative signed value. */
static bool sc_pp_is_neg(uint64_t bits)
{
    return (bits >> 63u) != 0u;
}

/*
 * Magnitude of a signed value. The negation runs on uint64_t, so
 * INT64_MIN (whose magnitude has the same bit pattern) is safe.
 */
static uint64_t sc_pp_abs(uint64_t bits)
{
    return sc_pp_is_neg(bits) ? (uint64_t)0u - bits : bits;
}

/* Signed less than on two's complement patterns. */
static bool sc_pp_slt(uint64_t a, uint64_t b)
{
    if (sc_pp_is_neg(a) != sc_pp_is_neg(b)) {
        return sc_pp_is_neg(a);
    }
    return a < b;
}

/* Signed less or equal on two's complement patterns. */
static bool sc_pp_sle(uint64_t a, uint64_t b)
{
    return a == b || sc_pp_slt(a, b);
}

/*
 * Signed division truncating toward zero. The divisor is nonzero
 * (the division by zero check already ran on evaluated sides).
 */
static uint64_t sc_pp_sdiv(uint64_t a, uint64_t b)
{
    uint64_t quotient = sc_pp_abs(a) / sc_pp_abs(b);

    if (sc_pp_is_neg(a) != sc_pp_is_neg(b)) {
        return (uint64_t)0u - quotient;
    }
    return quotient;
}

/* Signed remainder; the sign follows the dividend. Divisor nonzero. */
static uint64_t sc_pp_smod(uint64_t a, uint64_t b)
{
    uint64_t remainder = sc_pp_abs(a) % sc_pp_abs(b);

    return sc_pp_is_neg(a) ? (uint64_t)0u - remainder : remainder;
}

/*
 * Arithmetic right shift of a signed pattern. The count is in
 * 0..63. The manual sign extension avoids relying on the host
 * behavior for a signed shift (documented implementation defined
 * choice: sign extension, matching the initial target).
 */
static uint64_t sc_pp_sar(uint64_t bits, unsigned count)
{
    uint64_t logical = bits >> count;

    if (count == 0u || !sc_pp_is_neg(bits)) {
        return logical;
    }
    return logical | ((~(uint64_t)0u) << (64u - (uint64_t)count));
}

/* ---- stack push helpers ------------------------------------------------ */

/* Doubles the value stack; false on overflow or arena failure. */
static bool sc_pp_push_value(SC_PpExprState *st, SC_PpNum value)
{
    if (st->value_count == st->value_capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_PpNum *grown;

        if (st->value_capacity > (SIZE_MAX >> 1u)) {
            st->failed = true;
            return false;
        }
        new_capacity = st->value_capacity == 0u
                           ? (size_t)SC_PP_VALUES_INITIAL
                           : st->value_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_PpNum), &new_bytes)) {
            st->failed = true;
            return false;
        }
        grown = (SC_PpNum *)sc_arena_alloc(&st->arena, new_bytes,
                                           _Alignof(SC_PpNum));
        if (grown == NULL) {
            st->failed = true;
            return false;
        }
        if (st->value_count != 0u) {
            sc_memcpy(grown, st->values,
                      st->value_count * sizeof(SC_PpNum));
        }
        st->values = grown;
        st->value_capacity = new_capacity;
    }
    st->values[st->value_count] = value;
    st->value_count++;
    return true;
}

/* Doubles the operator stack; false on overflow or arena failure. */
static bool sc_pp_push_op(SC_PpExprState *st, const SC_PpOp *op)
{
    if (st->op_count == st->op_capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_PpOp *grown;

        if (st->op_capacity > (SIZE_MAX >> 1u)) {
            st->failed = true;
            return false;
        }
        new_capacity = st->op_capacity == 0u
                           ? (size_t)SC_PP_OPS_INITIAL
                           : st->op_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_PpOp), &new_bytes)) {
            st->failed = true;
            return false;
        }
        grown = (SC_PpOp *)sc_arena_alloc(&st->arena, new_bytes,
                                          _Alignof(SC_PpOp));
        if (grown == NULL) {
            st->failed = true;
            return false;
        }
        if (st->op_count != 0u) {
            sc_memcpy(grown, st->ops, st->op_count * sizeof(SC_PpOp));
        }
        st->ops = grown;
        st->op_capacity = new_capacity;
    }
    st->ops[st->op_count] = *op;
    st->op_count++;
    return true;
}

/* ---- reductions -------------------------------------------------------- */

/*
 * Applies one binary operator to complete operands, pushes the
 * result, and performs the evaluated side range checks (I4). The
 * result type follows the usual arithmetic conversions; && and ||
 * yield int. Range check failures are located at the operator
 * entry's origin token (SC_PP_FAIL_OP).
 */
static void sc_pp_apply_binary(SC_PpExprState *st, const SC_PpOp *op,
                               SC_PpNum left, SC_PpNum right)
{
    SC_PpNum out;
    uint8_t kind = op->kind;
    bool common_signed = left.is_signed && right.is_signed;
    bool live = left.evaluated && right.evaluated;

    out.bits = 0u;
    out.is_signed = common_signed;
    out.evaluated = left.evaluated && right.evaluated;

    switch (kind) {
    case SC_PPOP_MUL:
        out.bits = left.bits * right.bits;
        break;
    case SC_PPOP_ADD:
        out.bits = left.bits + right.bits;
        break;
    case SC_PPOP_SUB:
        out.bits = left.bits - right.bits;
        break;
    case SC_PPOP_DIV:
        if (right.bits == 0u) {
            if (live) {
                SC_PP_FAIL_OP(st, op, "division by zero in preprocessor "
                                "expression");
                return;
            }
            out.bits = 0u; /* suppressed: discarded by I2 */
        } else if (common_signed) {
            out.bits = sc_pp_sdiv(left.bits, right.bits);
        } else {
            out.bits = left.bits / right.bits;
        }
        break;
    case SC_PPOP_MOD:
        if (right.bits == 0u) {
            if (live) {
                SC_PP_FAIL_OP(st, op, "division by zero in preprocessor "
                                "expression");
                return;
            }
            out.bits = 0u; /* suppressed: discarded by I2 */
        } else if (common_signed) {
            out.bits = sc_pp_smod(left.bits, right.bits);
        } else {
            out.bits = left.bits % right.bits;
        }
        break;
    case SC_PPOP_SHL:
    case SC_PPOP_SHR: {
        bool bad = (common_signed && sc_pp_is_neg(right.bits)) ||
                   right.bits >= 64u;
        unsigned count;

        if (bad) {
            if (live) {
                SC_PP_FAIL_OP(st, op, "shift count out of range in "
                                "preprocessor expression");
                return;
            }
            out.bits = 0u; /* suppressed: discarded by I2 */
            break;
        }
        count = (unsigned)right.bits; /* at most 63 here */
        if (kind == SC_PPOP_SHL) {
            out.bits = left.bits << count; /* defined wrap semantics */
        } else if (common_signed) {
            out.bits = sc_pp_sar(left.bits, count);
        } else {
            out.bits = left.bits >> count;
        }
        break;
    }
    case SC_PPOP_BAND:
        out.bits = left.bits & right.bits;
        break;
    case SC_PPOP_BXOR:
        out.bits = left.bits ^ right.bits;
        break;
    case SC_PPOP_BOR:
        out.bits = left.bits | right.bits;
        break;
    case SC_PPOP_EQ:
        out.bits = (left.bits == right.bits) ? (uint64_t)1u : (uint64_t)0u;
        out.is_signed = true;
        break;
    case SC_PPOP_NE:
        out.bits = (left.bits != right.bits) ? (uint64_t)1u : (uint64_t)0u;
        out.is_signed = true;
        break;
    case SC_PPOP_LT:
        out.bits = common_signed
                       ? (sc_pp_slt(left.bits, right.bits)
                              ? (uint64_t)1u
                              : (uint64_t)0u)
                       : (left.bits < right.bits ? (uint64_t)1u
                                                 : (uint64_t)0u);
        out.is_signed = true;
        break;
    case SC_PPOP_GT:
        out.bits = common_signed
                       ? (sc_pp_slt(right.bits, left.bits)
                              ? (uint64_t)1u
                              : (uint64_t)0u)
                       : (left.bits > right.bits ? (uint64_t)1u
                                                 : (uint64_t)0u);
        out.is_signed = true;
        break;
    case SC_PPOP_LE:
        out.bits = common_signed
                       ? (sc_pp_sle(left.bits, right.bits)
                              ? (uint64_t)1u
                              : (uint64_t)0u)
                       : (left.bits <= right.bits ? (uint64_t)1u
                                                  : (uint64_t)0u);
        out.is_signed = true;
        break;
    case SC_PPOP_GE:
        out.bits = common_signed
                       ? (sc_pp_sle(right.bits, left.bits)
                              ? (uint64_t)1u
                              : (uint64_t)0u)
                       : (left.bits >= right.bits ? (uint64_t)1u
                                                  : (uint64_t)0u);
        out.is_signed = true;
        break;
    case SC_PPOP_LAND:
        out.bits = (left.bits != 0u && right.bits != 0u) ? (uint64_t)1u
                                                         : (uint64_t)0u;
        out.is_signed = true;
        out.evaluated = left.evaluated; /* R5: controlling side */
        break;
    case SC_PPOP_LOR:
        out.bits = (left.bits != 0u || right.bits != 0u) ? (uint64_t)1u
                                                        : (uint64_t)0u;
        out.is_signed = true;
        out.evaluated = left.evaluated; /* R5: controlling side */
        break;
    default:
        st->failed = true; /* unreachable: kinds are validated upstream */
        return;
    }
    (void)sc_pp_push_value(st, out);
}

/*
 * Pops one operator and reduces it (rule R5). The caller guarantees
 * the top is reducible: a binary or unary operator, or a
 * conditional awaiting its third operand. LPAREN and a conditional
 * awaiting its middle are never passed here.
 */
static void sc_pp_reduce_top(SC_PpExprState *st)
{
    SC_PpOp op;

    if (st->op_count == 0u) {
        st->failed = true; /* defensive; every caller checks */
        return;
    }
    op = st->ops[st->op_count - 1u];
    st->op_count--;

    if (op.hold) {
        st->inhibit--; /* R3/R5: close the region this entry opened */
    }

    if (op.kind == SC_PPOP_TERNARY) {
        SC_PpNum control;
        SC_PpNum middle;
        SC_PpNum third;
        SC_PpNum out;

        if (op.ternary_state != SC_PP_TERNARY_THIRD ||
            st->value_count < 3u) {
            st->failed = true; /* defensive; reduce loops prevent this */
            return;
        }
        third = st->values[--st->value_count];
        middle = st->values[--st->value_count];
        control = st->values[--st->value_count];
        out.bits = (control.bits != 0u) ? middle.bits : third.bits;
        /* Unsigned when either branch type is unsigned (the
         * conditional's usual arithmetic conversions). */
        out.is_signed = middle.is_signed && third.is_signed;
        out.evaluated = op.control_evaluated; /* snapshot from '?' */
        (void)sc_pp_push_value(st, out);
        return;
    }

    if (op.kind == SC_PPOP_LPAREN) {
        st->failed = true; /* defensive; reduce loops stop at markers */
        return;
    }

    switch (op.kind) {
    case SC_PPOP_UNARY_PLUS:
    case SC_PPOP_UNARY_MINUS:
    case SC_PPOP_UNARY_NOT:
    case SC_PPOP_UNARY_COMPL: {
        SC_PpNum operand;
        SC_PpNum out;

        if (st->value_count < 1u) {
            st->failed = true; /* defensive; V1 prevents this */
            return;
        }
        operand = st->values[--st->value_count];
        out.bits = operand.bits;
        out.is_signed = operand.is_signed;
        out.evaluated = operand.evaluated;
        if (op.kind == SC_PPOP_UNARY_MINUS) {
            out.bits = (uint64_t)0u - operand.bits; /* defined wrap */
        } else if (op.kind == SC_PPOP_UNARY_NOT) {
            out.bits = (operand.bits == 0u) ? (uint64_t)1u : (uint64_t)0u;
            out.is_signed = true;
        } else if (op.kind == SC_PPOP_UNARY_COMPL) {
            out.bits = ~operand.bits;
        }
        (void)sc_pp_push_value(st, out);
        return;
    }
    default:
        break;
    }

    /* Binary operator. */
    {
        SC_PpNum left;
        SC_PpNum right;

        if (st->value_count < 2u) {
            st->failed = true; /* defensive; V1 prevents this */
            return;
        }
        right = st->values[--st->value_count];
        left = st->values[--st->value_count];
        sc_pp_apply_binary(st, &op, left, right);
    }
}

/* ---- constant parsing -------------------------------------------------- */

/* Hexadecimal digit value, or false. */
static bool sc_pp_hex_digit(char c, unsigned *out)
{
    if (c >= '0' && c <= '9') {
        *out = (unsigned)(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        *out = (unsigned)(c - 'a') + 10u;
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        *out = (unsigned)(c - 'A') + 10u;
        return true;
    }
    return false;
}

/* Digit value for the radix, or false (also rejects 8, 9 in octal
 * and 2..9 in binary). */
static bool sc_pp_digit_value(char c, unsigned radix, unsigned *out)
{
    unsigned value;

    if (c >= '0' && c <= '9') {
        value = (unsigned)(c - '0');
    } else if (radix == 16u) {
        return sc_pp_hex_digit(c, out);
    } else {
        return false;
    }
    if (value >= radix) {
        return false;
    }
    *out = value;
    return true;
}

/*
 * Classifies a spelling that failed integer parsing as a floating
 * constant: '.' anywhere, a valid exponent part (e/E for decimal
 * and octal shapes, p/P behind a 0x/0b prefix), or a trailing f/F
 * (which is never part of an integer suffix; behind 0x it is a hex
 * digit and integer parsing already succeeded).
 */
static bool sc_pp_is_float_shape(SC_String spelling)
{
    bool hexbin = false;
    size_t i;

    if (spelling.data == NULL) {
        return false;
    }
    if (spelling.length >= 2u && spelling.data[0] == '0') {
        char c = spelling.data[1];

        if (c == 'x' || c == 'X' || c == 'b' || c == 'B') {
            hexbin = true;
        }
    }
    for (i = 0u; i < spelling.length; ++i) {
        char c = spelling.data[i];
        char exponent = hexbin ? ((c == 'p' || c == 'P') ? c : '\0')
                               : ((c == 'e' || c == 'E') ? c : '\0');

        if (c == '.') {
            return true;
        }
        if (exponent != '\0') {
            size_t j = i + 1u;

            if (j < spelling.length &&
                (spelling.data[j] == '+' || spelling.data[j] == '-')) {
                ++j;
            }
            if (j < spelling.length && spelling.data[j] >= '0' &&
                spelling.data[j] <= '9') {
                return true;
            }
        }
    }
    if (!hexbin && spelling.length != 0u) {
        char last = spelling.data[spelling.length - 1u];

        if (last == 'f' || last == 'F') {
            return true;
        }
    }
    return false;
}

typedef enum {
    SC_PP_INT_OK,
    SC_PP_INT_TOO_LARGE,
    SC_PP_INT_INVALID
} SC_PpIntStatus;

/*
 * Parses one integer constant spelling (radix prefix, digits with
 * C23 digit separators, suffix) and selects the C23 pp type. The
 * value accumulates with an explicit overflow check; overflow is
 * reported only after the whole spelling validates. The suffix
 * grammar accepts exactly the C23 shapes u, ul, ull, l, lu, ll,
 * llu: at most one u/U, at most two case consistent l's, and the
 * u must stand before the whole l run or after it (an interleaved
 * spelling like "1lul" is invalid; more than one class switch
 * rejects it).
 */
static SC_PpIntStatus sc_pp_parse_integer(SC_String spelling, SC_PpNum *out)
{
    size_t i;
    unsigned radix;
    uint64_t value = 0u;
    bool overflow = false;
    bool have_digit = false;
    bool prev_separator = false;
    bool u_suffix = false;
    unsigned l_count = 0u;
    char l_case = '\0';
    char prev_class = '\0';
    unsigned class_switches = 0u;

    out->bits = 0u;
    out->is_signed = true;

    if (spelling.data == NULL || spelling.length == 0u) {
        return SC_PP_INT_INVALID;
    }

    /* Radix prefix. A lone "0" stays decimal here and is consumed as
     * a digit; a leading 0 with more characters is octal and the
     * leading zero itself counts as a digit. */
    if (spelling.length >= 2u && spelling.data[0] == '0') {
        char second = spelling.data[1];

        if (second == 'x' || second == 'X') {
            radix = 16u;
            i = 2u;
        } else if (second == 'b' || second == 'B') {
            radix = 2u;
            i = 2u;
        } else {
            radix = 8u;
            i = 1u;
            have_digit = true; /* the leading zero */
        }
    } else {
        radix = 10u;
        i = 0u;
    }

    /* Digit region: separators must sit between two digits of the
     * radix. */
    while (i < spelling.length) {
        char c = spelling.data[i];
        unsigned digit = 0u;

        if (c == '\'') {
            if (!have_digit || prev_separator) {
                return SC_PP_INT_INVALID;
            }
            if (i + 1u >= spelling.length ||
                !sc_pp_digit_value(spelling.data[i + 1u], radix, &digit)) {
                return SC_PP_INT_INVALID;
            }
            prev_separator = true;
            ++i;
            continue;
        }
        if (!sc_pp_digit_value(c, radix, &digit)) {
            break;
        }
        if (!overflow) {
            uint64_t limit = (UINT64_MAX - (uint64_t)digit) / (uint64_t)radix;

            if (value > limit) {
                overflow = true;
            } else {
                value = value * (uint64_t)radix + (uint64_t)digit;
            }
        }
        have_digit = true;
        prev_separator = false;
        ++i;
    }

    /* Suffix region: u/U and l/L, ll/LL case consistent, in either
     * order (u before the whole l run or after it; the switch count
     * rejects interleavings like "1lul"). */
    while (i < spelling.length) {
        char c = spelling.data[i];
        char class = '\0';

        if (c == 'u' || c == 'U') {
            if (u_suffix) {
                return SC_PP_INT_INVALID;
            }
            u_suffix = true;
            class = 'u';
        } else if (c == 'l' || c == 'L') {
            if (l_count >= 2u) {
                return SC_PP_INT_INVALID;
            }
            if (l_count == 1u && c != l_case) {
                return SC_PP_INT_INVALID; /* lL or Ll is invalid */
            }
            l_case = c;
            ++l_count;
            class = 'l';
        } else {
            break;
        }
        if (prev_class != '\0' && class != prev_class) {
            ++class_switches;
            if (class_switches >= 2u) {
                return SC_PP_INT_INVALID; /* l u l or u l u */
            }
        }
        prev_class = class;
        ++i;
    }

    if (i != spelling.length || !have_digit) {
        return SC_PP_INT_INVALID; /* trailing garbage or bare prefix */
    }
    if (overflow) {
        return SC_PP_INT_TOO_LARGE;
    }

    /* C23 6.10.1 type selection: the constant typing matrix in the
     * banner. Decimal has no unsigned fallback; hex, octal, and
     * binary fall back to uintmax_t above INT64_MAX with or
     * without l/ll. */
    if (u_suffix) {
        out->bits = value;
        out->is_signed = false;
        return SC_PP_INT_OK;
    }
    if (value <= (uint64_t)INT64_MAX) {
        out->bits = value;
        out->is_signed = true;
        return SC_PP_INT_OK;
    }
    if (radix == 10u) {
        /* Decimal, no suffix or l/L/ll/LL: intmax_t only. */
        return SC_PP_INT_TOO_LARGE;
    }
    /* Hex/octal/binary above INT64_MAX without u: uintmax_t. */
    out->bits = value;
    out->is_signed = false;
    return SC_PP_INT_OK;
}

/*
 * Parses one character constant spelling including the surrounding
 * quotes. The body must be exactly one character or one escape
 * sequence resolving to one byte of at most 255. The result is the
 * (int)(signed char)c value of the initial target, expressed as a
 * two's complement pattern without host signed conversion.
 */
static bool sc_pp_parse_char(SC_String spelling, uint64_t *bits_out)
{
    size_t length = spelling.length;
    size_t pos;
    unsigned char cval;

    *bits_out = 0u;
    if (spelling.data == NULL || length < 2u) {
        return false;
    }
    if (spelling.data[0] != '\'' || spelling.data[length - 1u] != '\'') {
        return false;
    }

    pos = 1u;
    if (pos + 1u >= length) {
        return false; /* '' is empty */
    }

    if (spelling.data[pos] == '\\') {
        char escape;

        ++pos;
        if (pos >= length - 1u) {
            return false; /* lone backslash before the quote */
        }
        escape = spelling.data[pos];
        ++pos;
        switch (escape) {
        case 'n':
            cval = 10u;
            break;
        case 't':
            cval = 9u;
            break;
        case 'r':
            cval = 13u;
            break;
        case 'a':
            cval = 7u;
            break;
        case 'b':
            cval = 8u;
            break;
        case 'f':
            cval = 12u;
            break;
        case 'v':
            cval = 11u;
            break;
        case '\\':
            cval = 92u;
            break;
        case '\'':
            cval = 39u;
            break;
        case '"':
            cval = 34u;
            break;
        case '?':
            cval = 63u;
            break;
        default:
            if (escape >= '0' && escape <= '7') {
                unsigned value = (unsigned)(escape - '0');
                unsigned digits = 1u;

                while (digits < 3u && pos < length - 1u &&
                       spelling.data[pos] >= '0' &&
                       spelling.data[pos] <= '7') {
                    value = value * 8u +
                            (unsigned)(spelling.data[pos] - '0');
                    ++pos;
                    ++digits;
                }
                if (value > 255u) {
                    return false; /* octal value above unsigned char */
                }
                cval = (unsigned char)value;
            } else if (escape == 'x') {
                unsigned value = 0u;
                unsigned digits = 0u;

                while (pos < length - 1u) {
                    unsigned digit;

                    if (!sc_pp_hex_digit(spelling.data[pos], &digit)) {
                        break;
                    }
                    value = value * 16u + digit;
                    if (value > 255u) {
                        return false; /* above unsigned char */
                    }
                    ++pos;
                    ++digits;
                }
                if (digits == 0u) {
                    return false; /* \x needs at least one digit */
                }
                cval = (unsigned char)value;
            } else {
                return false; /* unknown escape */
            }
            break;
        }
    } else {
        cval = (unsigned char)spelling.data[pos];
        ++pos;
    }

    if (pos != length - 1u) {
        return false; /* more than one character in the body */
    }

    /* (int)(signed char)c without any host signed conversion. */
    if (cval <= 127u) {
        *bits_out = (uint64_t)cval;
    } else {
        *bits_out = (uint64_t)0u - ((uint64_t)256u - (uint64_t)cval);
    }
    return true;
}

/* ---- token handlers ---------------------------------------------------- */

/*
 * Pushes one primary value. The evaluated flag comes from the
 * current inhibit depth (value model). Two primaries in a row are
 * diagnosed.
 */
static void sc_pp_push_primary(SC_PpExprState *st, SC_PpNum value)
{
    if (!st->await_operand) {
        SC_PP_FAIL(st, "unexpected token in preprocessor expression");
        return;
    }
    value.evaluated = (st->inhibit == 0u);
    if (sc_pp_push_value(st, value)) {
        st->await_operand = false;
    }
}

/* pp number: integer constant, floating constant, or invalid. */
static void sc_pp_on_number(SC_PpExprState *st, const SC_Token *token)
{
    SC_String spelling = st->spell(st->spell_user, token);
    SC_PpNum value;
    SC_PpIntStatus status;

    if (spelling.data == NULL) {
        spelling.length = 0u;
    }
    status = sc_pp_parse_integer(spelling, &value);
    if (status == SC_PP_INT_OK) {
        sc_pp_push_primary(st, value);
        return;
    }
    if (status == SC_PP_INT_TOO_LARGE) {
        SC_PP_FAIL(st, "integer constant is too large");
        return;
    }
    if (sc_pp_is_float_shape(spelling)) {
        SC_PP_FAIL(st, "floating constant in preprocessor expression");
        return;
    }
    SC_PP_FAIL(st, "invalid integer constant in preprocessor expression");
}

/* Character constant primary. */
static void sc_pp_on_char(SC_PpExprState *st, const SC_Token *token)
{
    SC_String spelling;
    SC_PpNum value;

    if ((token->flags & SC_TOKEN_FLAG_PREFIXED) != 0u) {
        SC_PP_FAIL(st, "prefixed character constant is not supported");
        return;
    }
    spelling = st->spell(st->spell_user, token);
    if (spelling.data == NULL) {
        spelling.length = 0u;
    }
    value.bits = 0u;
    value.is_signed = true;
    if (!sc_pp_parse_char(spelling, &value.bits)) {
        SC_PP_FAIL(st, "invalid character constant in preprocessor "
                       "expression");
        return;
    }
    sc_pp_push_primary(st, value);
}

/* Identifier primary: "defined" is diagnosed, anything else is 0. */
static void sc_pp_on_identifier(SC_PpExprState *st, const SC_Token *token)
{
    static const char defined_spelling[] = "defined";
    SC_String spelling = st->spell(st->spell_user, token);
    SC_String defined_word;
    SC_PpNum value;

    if (spelling.data == NULL) {
        spelling.length = 0u;
    }
    defined_word.data = defined_spelling;
    defined_word.length = sizeof(defined_spelling) - 1u;
    if (sc_str_equal(spelling, defined_word)) {
        SC_PP_FAIL(st, "defined operator appears after macro expansion");
        return;
    }
    value.bits = 0u; /* C23 6.10.1: remaining identifiers are 0 */
    value.is_signed = true;
    sc_pp_push_primary(st, value);
}

/* '(' in operand position pushes a grouping marker. */
static void sc_pp_on_lparen(SC_PpExprState *st)
{
    SC_PpOp entry;

    if (!st->await_operand) {
        SC_PP_FAIL(st, "unexpected token in preprocessor expression");
        return;
    }
    entry.kind = SC_PPOP_LPAREN;
    entry.ternary_state = SC_PP_TERNARY_MIDDLE;
    entry.control_bits = 0u;
    entry.control_evaluated = false;
    entry.op_file_id = st->cur_file_id;
    entry.op_offset = st->cur_offset;
    entry.hold = false;
    (void)sc_pp_push_op(st, &entry);
}

/*
 * ')' closes a group: reduce everything the '(' opened, diagnose an
 * awaiting middle conditional as "missing ':'", then discard the
 * marker. The grouped value stays on the operand stack.
 */
static void sc_pp_on_rparen(SC_PpExprState *st)
{
    if (st->await_operand) {
        SC_PP_FAIL(st, "expected expression");
        return;
    }
    for (;;) {
        SC_PpOp *top;

        if (st->op_count == 0u) {
            SC_PP_FAIL(st, "unexpected ')' in preprocessor expression");
            return;
        }
        top = &st->ops[st->op_count - 1u];
        if (top->kind == SC_PPOP_LPAREN) {
            st->op_count--; /* grouping complete; the value stays */
            return;
        }
        if (top->kind == SC_PPOP_TERNARY &&
            top->ternary_state == SC_PP_TERNARY_MIDDLE) {
            SC_PP_FAIL(st, "missing ':' in preprocessor expression");
            return;
        }
        sc_pp_reduce_top(st); /* invariant V2: op_count decreases */
        if (st->failed) {
            return;
        }
    }
}

/* Prefix operator push (caller guarantees operand position). */
static void sc_pp_on_prefix(SC_PpExprState *st, uint8_t kind)
{
    SC_PpOp entry;

    entry.kind = kind;
    entry.ternary_state = SC_PP_TERNARY_MIDDLE;
    entry.control_bits = 0u;
    entry.control_evaluated = false;
    entry.op_file_id = st->cur_file_id;
    entry.op_offset = st->cur_offset;
    entry.hold = false;
    (void)sc_pp_push_op(st, &entry);
}

/*
 * Binary operator: reduce equal or tighter binding tops (left
 * associativity), then push. An awaiting conditional is never
 * reduced here (its third operand continues accumulating), which
 * also implements the conditional's right associativity. && and
 * || decide their inhibit region from the completed left operand
 * before the push (rules R1, R2).
 */
static void sc_pp_on_binary(SC_PpExprState *st, uint8_t kind)
{
    SC_PpOp entry;
    SC_PpNum left;
    uint8_t precedence = sc_pp_op_prec[kind];

    if (st->await_operand) {
        SC_PP_FAIL(st, "expected expression");
        return;
    }
    while (st->op_count != 0u) {
        SC_PpOp *top = &st->ops[st->op_count - 1u];

        if (top->kind == SC_PPOP_LPAREN || top->kind == SC_PPOP_TERNARY) {
            break;
        }
        if (sc_pp_op_prec[top->kind] < precedence) {
            break;
        }
        sc_pp_reduce_top(st); /* invariant V2 */
        if (st->failed) {
            return;
        }
    }
    if (st->value_count == 0u) {
        SC_PP_FAIL(st, "expected expression"); /* defensive; V1 */
        return;
    }
    left = st->values[st->value_count - 1u];

    entry.kind = kind;
    entry.ternary_state = SC_PP_TERNARY_MIDDLE;
    entry.control_bits = 0u;
    entry.control_evaluated = false;
    entry.op_file_id = st->cur_file_id;
    entry.op_offset = st->cur_offset;
    entry.hold = false;
    if (kind == SC_PPOP_LAND) {
        entry.hold = left.evaluated && left.bits == 0u;
    } else if (kind == SC_PPOP_LOR) {
        entry.hold = left.evaluated && left.bits != 0u;
    }
    if (sc_pp_push_op(st, &entry) && entry.hold) {
        st->inhibit++; /* open the region only after a live push */
    }
    st->await_operand = true;
}

/*
 * '?': reduce the tighter binding operators that complete the
 * control operand (a pending conditional is not reducible and has
 * equal precedence, so it stays: right associativity), snapshot the
 * control, then open the conditional with its middle region (R3).
 * The control value stays on the operand stack for the reduction.
 */
static void sc_pp_on_question(SC_PpExprState *st)
{
    SC_PpOp entry;
    SC_PpNum control;

    if (st->await_operand) {
        SC_PP_FAIL(st, "expected expression");
        return;
    }
    while (st->op_count != 0u) {
        SC_PpOp *top = &st->ops[st->op_count - 1u];

        if (top->kind == SC_PPOP_LPAREN || top->kind == SC_PPOP_TERNARY) {
            break; /* the conditional is the loosest operator */
        }
        sc_pp_reduce_top(st); /* invariant V2 */
        if (st->failed) {
            return;
        }
    }
    if (st->value_count == 0u) {
        SC_PP_FAIL(st, "expected expression"); /* defensive; V1 */
        return;
    }
    control = st->values[st->value_count - 1u];

    entry.kind = SC_PPOP_TERNARY;
    entry.ternary_state = SC_PP_TERNARY_MIDDLE;
    entry.control_bits = control.bits;
    entry.control_evaluated = control.evaluated;
    entry.op_file_id = st->cur_file_id;
    entry.op_offset = st->cur_offset;
    entry.hold = false;
    if (control.evaluated && control.bits == 0u) {
        entry.hold = true; /* control false: middle unevaluated */
    }
    if (sc_pp_push_op(st, &entry) && entry.hold) {
        st->inhibit++;
    }
    st->await_operand = true;
}

/*
 * ':': completes the middle operand of the innermost conditional
 * awaiting one. Every operator above it reduces first; an awaiting
 * third conditional is complete because ':' never extends an
 * expression. The matched entry releases its middle hold and
 * installs the third region hold (R3). A stray ':' is diagnosed.
 */
static void sc_pp_on_colon(SC_PpExprState *st)
{
    if (st->await_operand) {
        SC_PP_FAIL(st, "expected expression"); /* 'a ?: b' is invalid */
        return;
    }
    for (;;) {
        SC_PpOp *top;

        if (st->op_count == 0u) {
            SC_PP_FAIL(st, "unexpected token in preprocessor "
                           "expression");
            return;
        }
        top = &st->ops[st->op_count - 1u];
        if (top->kind == SC_PPOP_LPAREN) {
            SC_PP_FAIL(st, "unexpected token in preprocessor "
                           "expression");
            return;
        }
        if (top->kind == SC_PPOP_TERNARY &&
            top->ternary_state == SC_PP_TERNARY_MIDDLE) {
            break; /* the match target */
        }
        sc_pp_reduce_top(st); /* invariant V2 */
        if (st->failed) {
            return;
        }
    }
    {
        SC_PpOp *query = &st->ops[st->op_count - 1u];

        if (query->hold) {
            st->inhibit--; /* release the middle region */
            query->hold = false;
        }
        query->ternary_state = SC_PP_TERNARY_THIRD;
        if (query->control_evaluated && query->control_bits != 0u) {
            st->inhibit++; /* control true: third region unevaluated */
            query->hold = true;
        }
    }
    st->await_operand = true;
}

/* ---- public interface -------------------------------------------------- */

SC_PpExpr *sc_pp_expr_create(SC_PpTokenSource token_source, void *source_user,
                             SC_PpSpellingFn spell, void *spell_user)
{
    SC_PpExprState *st = &sc_pp_expr_instance;

    /* Repeated create without destroy: release the previous state,
     * mirroring the interner instance discipline. */
    if (st->live) {
        sc_pp_expr_destroy(NULL);
    }
    /* Both callbacks are required: the evaluator resolves every
     * pp number, character constant, and identifier spelling. */
    if (token_source == NULL || spell == NULL) {
        return NULL;
    }
    if (sc_arena_init(&st->arena, 0u, 0u) != SC_OK) {
        return NULL;
    }
    st->source = token_source;
    st->source_user = source_user;
    st->spell = spell;
    st->spell_user = spell_user;
    /* Diagnostic locations: cache the process-wide source manager
     * singleton (sc_source_create returns the existing manager
     * when the pipeline already built it); a NULL cache leaves
     * every diagnostic on the zeroed fallback location. */
    st->sources = sc_source_create();
    st->cur_file_id = 0u;
    st->cur_offset = 0u;
    st->values = NULL;
    st->value_count = 0u;
    st->value_capacity = 0u;
    st->ops = NULL;
    st->op_count = 0u;
    st->op_capacity = 0u;
    st->inhibit = 0u;
    st->await_operand = true;
    st->failed = false;
    st->live = true;
    return (SC_PpExpr *)st;
}

void sc_pp_expr_destroy(SC_PpExpr *expr)
{
    SC_PpExprState *st = &sc_pp_expr_instance;

    (void)expr; /* single instance: the handle is not the state */
    if (!st->live) {
        return;
    }
    sc_arena_destroy(&st->arena);
    sc_memset(st, 0, sizeof(*st));
}

SC_PpValue sc_pp_expr_evaluate(SC_PpExpr *expr)
{
    SC_PpExprState *st = &sc_pp_expr_instance;

    if (expr == NULL || !st->live) {
        return sc_pp_invalid_value();
    }

    /* Fresh run: rewind the workspace and reset all parser state.
     * Nothing is carried across evaluations (contract). */
    sc_arena_reset(&st->arena);
    st->values = NULL;
    st->value_count = 0u;
    st->value_capacity = 0u;
    st->ops = NULL;
    st->op_count = 0u;
    st->op_capacity = 0u;
    st->cur_file_id = 0u;
    st->cur_offset = 0u;
    st->inhibit = 0u;
    st->await_operand = true;
    st->failed = false;

    for (;;) {
        SC_Token token;
        SC_Status status = st->source(st->source_user, &token);
        uint16_t kind;

        if (status != SC_OK) {
            /* Source failure: abort without a diagnostic (the
             * source layer owns the reporting for its statuses). */
            return sc_pp_invalid_value();
        }
        kind = token.kind;
        if (kind == SC_TOKEN_EOF) {
            break; /* the source repeats EOF forever; stop at first */
        }
        /* The failing token of every failure path below that is
         * tied to the token being processed (and the fallback for
         * failures tied to none). The EOF sentinel never reaches
         * here: it repeats a synthetic zero offset. */
        st->cur_file_id = token.file_id;
        st->cur_offset = token.offset;

        switch (kind) {
        case SC_TOKEN_PP_NUMBER:
            sc_pp_on_number(st, &token);
            break;
        case SC_TOKEN_CHAR_CONST:
            sc_pp_on_char(st, &token);
            break;
        case SC_TOKEN_IDENTIFIER:
            sc_pp_on_identifier(st, &token);
            break;
        case SC_TOKEN_KW_TRUE: {
            SC_PpNum value;

            value.bits = 1u;
            value.is_signed = true;
            sc_pp_push_primary(st, value);
            break;
        }
        case SC_TOKEN_KW_FALSE: {
            SC_PpNum value;

            value.bits = 0u;
            value.is_signed = true;
            sc_pp_push_primary(st, value);
            break;
        }
        case SC_TOKEN_LPAREN:
            sc_pp_on_lparen(st);
            break;
        case SC_TOKEN_RPAREN:
            sc_pp_on_rparen(st);
            break;
        case SC_TOKEN_QUESTION:
            sc_pp_on_question(st);
            break;
        case SC_TOKEN_COLON:
            sc_pp_on_colon(st);
            break;
        case SC_TOKEN_PLUS:
            if (st->await_operand) {
                sc_pp_on_prefix(st, SC_PPOP_UNARY_PLUS);
            } else {
                sc_pp_on_binary(st, SC_PPOP_ADD);
            }
            break;
        case SC_TOKEN_MINUS:
            if (st->await_operand) {
                sc_pp_on_prefix(st, SC_PPOP_UNARY_MINUS);
            } else {
                sc_pp_on_binary(st, SC_PPOP_SUB);
            }
            break;
        case SC_TOKEN_TILDE:
            if (!st->await_operand) {
                SC_PP_FAIL(st, "unexpected token in preprocessor "
                               "expression");
                break;
            }
            sc_pp_on_prefix(st, SC_PPOP_UNARY_COMPL);
            break;
        case SC_TOKEN_BANG:
            if (!st->await_operand) {
                SC_PP_FAIL(st, "unexpected token in preprocessor "
                               "expression");
                break;
            }
            sc_pp_on_prefix(st, SC_PPOP_UNARY_NOT);
            break;
        case SC_TOKEN_STAR:
            sc_pp_on_binary(st, SC_PPOP_MUL);
            break;
        case SC_TOKEN_SLASH:
            sc_pp_on_binary(st, SC_PPOP_DIV);
            break;
        case SC_TOKEN_PERCENT:
            sc_pp_on_binary(st, SC_PPOP_MOD);
            break;
        case SC_TOKEN_LSHIFT:
            sc_pp_on_binary(st, SC_PPOP_SHL);
            break;
        case SC_TOKEN_RSHIFT:
            sc_pp_on_binary(st, SC_PPOP_SHR);
            break;
        case SC_TOKEN_LT:
            sc_pp_on_binary(st, SC_PPOP_LT);
            break;
        case SC_TOKEN_GT:
            sc_pp_on_binary(st, SC_PPOP_GT);
            break;
        case SC_TOKEN_LE:
            sc_pp_on_binary(st, SC_PPOP_LE);
            break;
        case SC_TOKEN_GE:
            sc_pp_on_binary(st, SC_PPOP_GE);
            break;
        case SC_TOKEN_EQ:
            sc_pp_on_binary(st, SC_PPOP_EQ);
            break;
        case SC_TOKEN_NE:
            sc_pp_on_binary(st, SC_PPOP_NE);
            break;
        case SC_TOKEN_AMP:
            sc_pp_on_binary(st, SC_PPOP_BAND);
            break;
        case SC_TOKEN_CARET:
            sc_pp_on_binary(st, SC_PPOP_BXOR);
            break;
        case SC_TOKEN_PIPE:
            sc_pp_on_binary(st, SC_PPOP_BOR);
            break;
        case SC_TOKEN_ANDAND:
            sc_pp_on_binary(st, SC_PPOP_LAND);
            break;
        case SC_TOKEN_OROR:
            sc_pp_on_binary(st, SC_PPOP_LOR);
            break;
        default:
            /* C23 6.10.1p4: after macro expansion every remaining
             * keyword except true and false (consumed by their cases
             * above) is replaced by 0, the same primary as an
             * identifier. Assignment, comma, strings, error tokens,
             * and every other punctuator are not operators of a pp
             * expression. */
            if (kind >= (uint16_t)SC_TOKEN_KEYWORD_FIRST &&
                kind <= (uint16_t)SC_TOKEN_KEYWORD_LAST) {
                SC_PpNum value;

                value.bits = 0u;
                value.is_signed = true;
                sc_pp_push_primary(st, value);
                break;
            }
            SC_PP_FAIL(st, "unexpected token in preprocessor "
                           "expression");
            break;
        }
        if (st->failed) {
            return sc_pp_invalid_value();
        }
    }

    /* EOF: an operand was expected, so the expression is empty or
     * truncated (the two cases the contract distinguishes). */
    if (st->await_operand) {
        if (st->value_count == 0u && st->op_count == 0u) {
            SC_PP_FAIL(st, "expected expression");
        } else {
            SC_PP_FAIL(st, "unexpected token in preprocessor "
                           "expression");
        }
        return sc_pp_invalid_value();
    }

    /* Reduce everything the expression left open. */
    while (st->op_count != 0u) {
        SC_PpOp *top = &st->ops[st->op_count - 1u];

        if (top->kind == SC_PPOP_LPAREN) {
            SC_PP_FAIL(st, "missing ')' in preprocessor expression");
            return sc_pp_invalid_value();
        }
        if (top->kind == SC_PPOP_TERNARY &&
            top->ternary_state == SC_PP_TERNARY_MIDDLE) {
            SC_PP_FAIL(st, "missing ':' in preprocessor expression");
            return sc_pp_invalid_value();
        }
        sc_pp_reduce_top(st); /* invariant V2 */
        if (st->failed) {
            return sc_pp_invalid_value();
        }
    }

    /* Exactly one complete value must remain (V1 plus the reduce
     * discipline); anything else is an internal invariant breach. */
    if (st->value_count != 1u) {
        SC_PP_FAIL(st, "unexpected token in preprocessor expression");
        return sc_pp_invalid_value();
    }
    {
        SC_PpValue result;

        result.value = st->values[0u].bits;
        result.is_signed = st->values[0u].is_signed;
        result.is_valid = true;
        return result;
    }
}
