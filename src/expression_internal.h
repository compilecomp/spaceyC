#ifndef SPACEYC_EXPRESSION_INTERNAL_H
#define SPACEYC_EXPRESSION_INTERNAL_H

/*
 * Shared internals of the expression engine (milestone M5).
 *
 * This is NOT a public contract: it is the internal seam between
 * src/expression.c (the explicit stack precedence parser, the
 * general mode reductions, and the public entries of
 * src/expression.h) and src/expression_const.c (the C23 integer
 * constant evaluation layer: literal parsing, typing rules, and
 * constant folding). Only those two files include it.
 *
 * The constant layer owns every C23 integer semantic rule (design
 * 2.3): literal typing, integer promotions, usual arithmetic
 * conversions, operator semantics on explicit width arithmetic
 * with undefined behavior detection, and the implementation
 * defined choices recorded in src/expression.h (arithmetic right
 * shift, modulo wrap conversions). The parser layer owns grammar,
 * sequencing, diagnostics wording, the token protocol, and the
 * reduction to selector calls in general mode (design 2.4).
 *
 * Storage: both layers work inside the engine's borrowed scratch
 * arena; the parser rewinds its per expression mark at entry and
 * on completion. No state survives between expressions.
 */

#include "scstd/base.h"
#include "scstd/arena.h"
#include "preprocessor.h"
#include "type.h"
#include "symbol.h"
#include "token.h"
#include "instruction.h"
#include "instruction_select.h"
#include "expression.h"

/* ---------------------------------------------------------------- */
/* Stacks (scratch arena grown; design 3.6 explicit nesting)         */
/* ---------------------------------------------------------------- */

/*
 * Operator stack entry. token_kind is the operator's token kind
 * (or a synthetic value below); precedence is the binding level;
 * location is the diagnostic anchor for the operator's reduction.
 * The aux fields carry pending state for operators that open
 * groups: the paren kind for '(', the arm index and labels for
 * '?:', the lvalue descriptor index for assignment forms.
 * suppress_save carries the engine's suppress_mode captured when
 * the entry opened a suppression window (see SC_ExprEngine below);
 * it is restore-only state, read by the reducer that closes the
 * window and never by anything else.
 */
typedef struct {
    uint16_t token_kind;
    uint8_t precedence;
    uint8_t flags;
    uint8_t suppress_save;
    uint32_t file_id;
    uint64_t offset;
    uint32_t aux_a;
    uint32_t aux_b;
} ScExprOp;

/* Synthetic operator tokens (outside the SC_TokenKind space). */
#define SC_XOP_GROUP      ((uint16_t)0x8000u) /* '(' pending      */
#define SC_XOP_CALL       ((uint16_t)0x8001u) /* postfix '('      */
#define SC_XOP_INDEX      ((uint16_t)0x8002u) /* postfix '['      */
#define SC_XOP_COND       ((uint16_t)0x8003u) /* '?'              */
#define SC_XOP_COND_MID   ((uint16_t)0x8004u) /* ':' of ?:        */
#define SC_XOP_CAST       ((uint16_t)0x8005u) /* (type) applied   */
#define SC_XOP_SIZEOF_T   ((uint16_t)0x8006u) /* sizeof(type)     */
#define SC_XOP_ALIGNOF_T  ((uint16_t)0x8007u) /* alignof(type)    */
#define SC_XOP_START      ((uint16_t)0x8008u) /* bottom sentinel  */

/* Op flags. */
#define SC_OPF_NONE        ((uint8_t)0u)
#define SC_OPF_RASSOC      ((uint8_t)1u << 0)  /* right associative */
#define SC_OPF_PREFIX      ((uint8_t)1u << 1)  /* prefix unary form */
/*
 * The parenthesized sizeof's operand entry is GROUP HELD: its
 * operand is the full parenthesized expression (C23 6.5.3: the
 * unary expression is the parenthesized form), so a precedence
 * reduce must NOT complete it at the first embedded binary or
 * conditional operator (that computed sizeof of the operator's
 * left operand alone and closed the unevaluated window early).
 * The entry reduces only at its group's close (reduce_above) or
 * the expression's end.
 */
#define SC_OPF_GROUP_HELD  ((uint8_t)1u << 2)

/*
 * The engine state. Created by sc_expr_create (expression.c).
 * The stacks live in the scratch arena: base points into it and
 * growth reallocates within the same arena (checked doubling;
 * the per expression mark rewinds everything at once).
 */
typedef struct SC_ExprEngine {
    SC_Preprocessor *pp;
    SC_Interner *interner;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Selector *selector;      /* NULL in constant only mode */
    SC_Spool *spool;            /* NULL in constant only mode */
    SC_Arena *scratch;
    SC_TypeNameFn typename_fn;  /* may be NULL */
    void *typename_ctx;
    SC_Token cur;               /* one token lookahead */
    bool have_cur;              /* cur is valid (entry pull) */
    SC_Token seed[2];           /* caller pre-pulled tokens */
    uint8_t seed_count;
    bool latched_error;         /* diagnosed; emit nothing more */
    bool constant_context;      /* parse entry mode */
    /*
     * Suppression mode. 0: none. 1: emission only (the unevaluated
     * operand of sizeof: no records are emitted, diagnostics still
     * fire, design 2.4). 2: dead branch (the right operand of a
     * decided short circuit operator, the untaken arm of a decided
     * conditional operator in a constant context): no emission and
     * constant folding undefined behavior diagnostics are
     * swallowed by sc_expr_diag_fold_ub; constraint and syntax
     * diagnostics still fire (GCC probes: gcc 14.2 accepts
     * `_Static_assert(0 && 1/0, "");` and `_Static_assert(1 ? 2 :
     * 1/0, "");` while still diagnosing undeclared identifiers in
     * dead branches).
     *
     * NESTING RULE (windows, not a mode switch): every suppression
     * window is owned by the operator entry that opened it. The
     * opening points are the sizeof operand entries (SC_XOP_SIZEOF,
     * mode 1), the decided short circuit push (mode 2 for a dead
     * right operand), and the decided conditional '?' push (mode 2
     * for a dead true arm). Each opening point captures the
     * CURRENT mode into the entry's suppress_save field BEFORE
     * changing it, and the reducer that closes the window
     * (SC_XOP_SIZEOF_T, the short circuit reducer, the conditional
     * reducer) restores suppress_mode from that field. The ':'
     * site of a decided conditional is a transition INSIDE its
     * window: a dead true arm hands the false arm back to the
     * saved mode (the enclosing window: 0 at top level, 1 inside a
     * sizeof operand, 2 inside a dead branch), and a dead false
     * arm switches to mode 2. Because each entry carries its own
     * saved value, windows nest to any depth in LIFO order
     * (sizeof inside a sizeof operand, a dead arm inside a sizeof
     * operand, sizeof inside a dead arm); a single engine level
     * save slot cannot express that. begin_expression resets the
     * mode for a fresh expression, and parse_once clears any
     * window an error left open.
     */
    uint8_t suppress_mode;
    ScExprOp *ops;              /* operator stack */
    size_t ops_count;
    size_t ops_cap;
    SC_Value *vals;             /* operand stack */
    size_t vals_count;
    size_t vals_cap;
    uint32_t depth_max;         /* deepest stacks seen (stats) */
    uint64_t stat_folded;
    uint64_t stat_emitted;
    uint64_t stat_expressions;
} SC_ExprEngine;

/* ---------------------------------------------------------------- */
/* Parser layer (expression.c), used by the constant layer           */
/* ---------------------------------------------------------------- */

/* Emits one error diagnostic at the token's location. The message
 * is a C string; wording follows src/parser.c style. */
void sc_expr_diag_error(SC_ExprEngine *e, const SC_Token *tok,
                        const char *message);

/* Emits one unsupported construct diagnostic (design 1.4: every
 * unsupported form is named, never silently approximated). */
void sc_expr_diag_unsupported(SC_ExprEngine *e, const SC_Token *tok,
                              const char *what, const char *milestone);

/*
 * Emits one constant folding undefined behavior diagnostic. This
 * channel is swallowed in dead branch suppression (mode 2); the
 * caller treats the fold as failed-but-suppressed and substitutes
 * a placeholder value. Constraint diagnostics use
 * sc_expr_diag_error and are never suppressed.
 */
void sc_expr_diag_fold_ub(SC_ExprEngine *e, const char *message);

/* Consumes one token into e->cur (the token protocol of
 * src/parser.c; see expression.h and the brief). */
void sc_expr_advance(SC_ExprEngine *e);

/* Returns the current token without consuming. */
const SC_Token *sc_expr_peek(SC_ExprEngine *e);

/* Stack pushes with checked growth (expression.c owns the
 * storage; both layers push). */
SC_Status sc_expr_push_op(SC_ExprEngine *e, const ScExprOp *op);
SC_Status sc_expr_push_val(SC_ExprEngine *e, const SC_Value *val);

/* Bounded error recovery: skips tokens per the brief's protocol
 * (stop before a terminator; do not consume it). */
void sc_expr_skip_to_end(SC_ExprEngine *e);

/* ---------------------------------------------------------------- */
/* Constant layer (expression_const.c), used by the parser           */
/* ---------------------------------------------------------------- */

/*
 * Builds the SC_Value for one constant primary token: an integer
 * literal (any radix, digit separators, every C23 suffix order
 * including z/uz/zu), or a character constant in the M4 basic
 * forms. Sets kind SC_LOC_IMMEDIATE, the C23 type id (first fit
 * over the LP64 builtins; probing rule recorded in the file), and
 * SC_VALUE_UNSIGNED from the type's sign. Returns SC_OK, or
 * SC_ERROR with the diagnostic emitted (unsupported literal form,
 * value too large for any type, malformed suffix).
 */
SC_Status sc_expr_const_literal(SC_ExprEngine *e, const SC_Token *tok,
                                SC_Value *out);

/*
 * The bool constants (true/false keywords): int constant 1/0 per
 * C23 (the keywords are of type bool; the engine records the C23
 * rule; if a GCC probe disagrees, the probe wins and is recorded).
 */
SC_Status sc_expr_const_bool(SC_ExprEngine *e, bool value,
                             SC_Value *out);

/*
 * C23 integer promotions (6.3.1.1): types narrower than int
 * promote to int; the result type id is returned unchanged
 * otherwise.
 */
uint32_t sc_expr_promoted_type(SC_ExprEngine *e, uint32_t type_id);

/*
 * C23 usual arithmetic conversions (6.3.1.8) for the implemented
 * integer kinds: returns the common type id of the two operand
 * type ids.
 */
uint32_t sc_expr_common_type(SC_ExprEngine *e, uint32_t a,
                             uint32_t b);

/* Type helpers over the borrowed table. */
uint8_t sc_expr_type_width(SC_ExprEngine *e, uint32_t type_id);
bool sc_expr_type_unsigned(SC_ExprEngine *e, uint32_t type_id);
bool sc_expr_type_integer(SC_ExprEngine *e, uint32_t type_id);

/*
 * Folds one semantic operation over constant operands. a and b
 * are SC_LOC_IMMEDIATE descriptors whose type ids are the POST
 * conversion operand types (the parser applies sc_expr_promoted_
 * type / sc_expr_common_type before calling). op is the semantic
 * operation; for unary ops b is NULL. result_type is the C result
 * type id the parser computed (the common type, or the target of
 * a cast, or int for comparisons and logical operators).
 *
 * On success returns true and fills *out with the folded
 * SC_LOC_IMMEDIATE descriptor of result_type. Every operation the
 * constant layer cannot fold returns false with was_error set to
 * false (not constant: a non constant operand class, a form
 * outside the integer profile) or true with the diagnostic already
 * emitted (undefined behavior in a constant context: signed
 * overflow, division or remainder by zero, shift count at or
 * beyond the width, negative signed left shift; the expression is
 * then not an integer constant expression).
 *
 * The short circuit operators and the conditional operator are
 * NOT folded here: the parser drives their branch discipline and
 * calls this only for the branch local arithmetic, because only
 * the taken branch is evaluated.
 *
 * Implementations follow the recorded choices: arithmetic right
 * shift, modulo wrap on out of range conversions, two's
 * complement bit patterns; all arithmetic in uint64_t with
 * explicit detection (no host signed overflow anywhere).
 */
bool sc_expr_const_fold(SC_ExprEngine *e, SC_SemanticOp op,
                        uint32_t result_type, const SC_Value *a,
                        const SC_Value *b, SC_Value *out,
                        bool *was_error);

/*
 * Converts one constant value to a target type (implicit and
 * explicit conversions share this; the modulo wrap rule). Returns
 * the converted immediate descriptor.
 */
SC_Value sc_expr_const_convert(SC_ExprEngine *e, uint32_t to_type,
                               const SC_Value *v);

/*
 * The semantic operation for one binary operator token kind, or
 * SC_SEMOP_COUNT when the token is not a binary operator the
 * engine implements (assignment forms and comma are parser
 * business). Signed/unsigned selection happens in the parser from
 * the operand types; this helper maps the token kind only.
 */
SC_SemanticOp sc_expr_binop_semantic(uint16_t token_kind);

/* The semantic operation for one prefix unary operator token. */
SC_SemanticOp sc_expr_unop_semantic(uint16_t token_kind);

#endif
