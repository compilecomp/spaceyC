#ifndef SPACEYC_EXPRESSION_H
#define SPACEYC_EXPRESSION_H

#include "scstd/base.h"
#include "preprocessor.h"
#include "type.h"
#include "symbol.h"
#include "instruction.h"
#include "instruction_select.h"

/*
 * Expression engine: explicit stack precedence parsing, integer
 * constant evaluation, and reduction time selection calls (design
 * sections 2.3, 2.4; milestone M5).
 *
 * NO AST. The parser is a Pratt style precedence parser driven by
 * an explicit growable operator and operand stack (design 2.3: no
 * input controlled nesting through host recursion; the stacks grow
 * in a scratch arena with checked arithmetic, design 3.6). Each
 * reduction consumes operand descriptors, invokes the online
 * instruction selector when the reduction is not constant folded
 * (design 2.4), and produces one compact SC_Value. No expression
 * node survives a reduction.
 *
 * Precedence is the ordinary C hierarchy (design 2.3 table):
 * postfix, unary, cast, multiplicative, additive, shift,
 * relational, equality, bitwise AND, XOR, OR, logical AND, logical
 * OR, conditional, assignment, comma.
 *
 * Constant expressions (design 2.3): integer constant evaluation
 * implements C integer literal type selection, integer promotions,
 * usual arithmetic conversions, signedness, shift constraints, and
 * constant expression restrictions using EXPLICIT target widths
 * (the LP64 data model from the type table, design 1.3). It never
 * relies on host signed overflow: arithmetic runs on uint64_t with
 * explicit overflow detection, and every operation that would be
 * undefined behavior in a constant context (signed overflow,
 * division or remainder by zero, shift count at or beyond the
 * width, negative signed left shift) is diagnosed and the
 * expression is rejected as non constant (C23 constant expression
 * rules).
 *
 * Implementation defined choices, recorded per design 1.3 and
 * matching GCC 14.2 -std=c23 (each probed during development):
 * - Signed right shift of a negative value is an arithmetic shift.
 * - Conversion of an out of range value to a signed integer type
 *   wraps modulo 2^N (two's complement).
 * - Plain char is signed; CHAR_BIT is 8.
 * - The C23 `z`/`u` size_t literal suffixes follow GCC's typing
 *   when supported (probed; see the test suite).
 *
 * Unevaluated operands: sizeof and alignof parse their operand
 * without evaluating it (design 2.4). In constant contexts the
 * operand of sizeof may be any expression; only its type is used,
 * and no instruction is emitted for it (emission is suppressed for
 * the operand subtree and restored after).
 *
 * M5 profile (design 1.4, plan.md): integer and character types,
 * bool, and the integer operators through assignment and comma are
 * implemented. Recognized and diagnosed as unsupported, never
 * silently approximated: floating operands in any operation
 * (design 2.3 forbids unverified host conversion; floating
 * arithmetic arrives with M9), pointer dereference, address of,
 * pointer arithmetic and pointer casts (M7), subscript, member
 * access, postfix calls (M6), compound literals, generic
 * selection, and nullptr (later milestones). Function calls are
 * diagnosed as unsupported until the call sequence milestone (M6).
 *
 * Storage: one engine borrows the preprocessor, the type table, the
 * symbol table, and (for general expression parsing) the selector
 * and spool. All transient state lives in a caller owned scratch
 * arena rewound after each expression; nothing dynamic is retained
 * between expressions (design 4.4 scratch_arena role: one parser
 * operation). Constant contexts require no selector: an engine
 * created without one folds constants and diagnoses every
 * construct that would require emission.
 */

typedef struct SC_ExprEngine SC_ExprEngine;

/*
 * Type name parser hook. Casts, sizeof, and alignof take type
 * operands (C23 type names: declaration specifiers plus an
 * abstract declarator). Specifier collection belongs to the
 * declaration parser (design 3.2 module boundary), so the engine
 * borrows the caller's type name parser: the callback parses one
 * complete type name starting at the engine's current token,
 * consumes through its end, and interns the type id through the
 * shared type table. The engine calls it at '(' when the next
 * token begins a type (a type keyword or a typedef name in the
 * ordinary namespace) and for sizeof/alignof parenthesized type
 * operands. Without a registered callback, cast expressions and
 * the type forms of sizeof/alignof are diagnosed as unsupported
 * (the expression forms of sizeof still work; the M5 parser
 * registers its collector at integration).
 */
/*
 * The FIRST token of the type name arrives as a parameter: the
 * engine holds it in its lookahead (it consumed the '(' and
 * peeked the type start to make the cast versus group decision),
 * and the preprocessor cannot push it back. The callback consumes
 * from first, then pulls the remaining tokens from the
 * preprocessor itself, through the matching ')'.
 */
typedef SC_Status (*SC_TypeNameFn)(void *context,
                                   const SC_Token *first,
                                   uint32_t *out_type_id);

SC_Status sc_expr_set_typename_parser(SC_ExprEngine *engine,
                                      SC_TypeNameFn parse,
                                      void *context);

/*
 * Seeds the engine's token stream with up to two tokens the caller
 * already pulled from the preprocessor (the declaration parser
 * keeps a current token plus one lookahead; when it hands an
 * expression to the engine mid stream, the preprocessor stands
 * ahead of the tokens the engine must see first). The seeds are
 * consumed before any fresh pull. The seeds SURVIVE the parse
 * entry (the entry resets its lookahead, not the caller's handoff:
 * they are consumed by the parse's first pulls); seeding twice
 * without an intervening parse is a caller error
 * (SC_INVALID_ARGUMENT). NULL first is rejected; NULL second
 * means only one seed.
 */
SC_Status sc_expr_seed(SC_ExprEngine *engine, const SC_Token *first,
                       const SC_Token *second);

/*
 * Takes back the engine's unconsumed lookahead token after a
 * parse: the one token the engine pulled beyond the expression's
 * end (the terminator that stopped it). Returns true and fills
 * *out when a leftover exists (the preprocessor stands just past
 * it; the CALLER now owns the token and must not pull it again);
 * false when the engine consumed to end of input. The declaration
 * parser uses this to restore its current token after an
 * expression parse without losing the terminator.
 */
bool sc_expr_take_leftover(SC_ExprEngine *engine, SC_Token *out);

/*
 * Constant expression result. is_constant is false when the
 * expression was syntactically valid but is not an integer
 * constant expression under C23 rules (a non constant operand, an
 * assignment, a function call, or a comma operator at the top
 * level); the diagnostic has already been emitted. Status is
 * SC_ERROR for any diagnosed expression (non constant, undefined
 * behavior in the constant context, unsupported construct) and
 * SC_OUT_OF_MEMORY for resource failure. On SC_OK: bits holds the
 * value in the width and signedness of type_id (the low bytes; no
 * sign extension is implied for unsigned or narrower types),
 * type_id is the result type per the usual arithmetic conversions,
 * is_unsigned reports the signedness for convenience.
 */
typedef struct {
    SC_Status status;
    bool is_constant;
    bool is_unsigned;
    uint64_t bits;
    uint32_t type_id;
} SC_ConstResult;

/*
 * Creates the engine. pp must be positioned at the first token of
 * the expression to parse. interner is the live identifier
 * interner (identifier resolution); types and symbols are the
 * live tables.
 * selector and spool come together: both NULL selects the
 * constant only configuration (constant contexts fold; every
 * construct that would emit is diagnosed as unsupported; the M5
 * parser configuration until function bodies arrive with M6);
 * both non NULL selects general mode: the engine emits through
 * the selector, allocates labels and defines label records on the
 * spool directly, and holds the spool's record discipline. A
 * mismatched pair (one NULL, one not) is rejected with NULL.
 * scratch is borrowed and must outlive the engine; the engine
 * rewinds its own per expression mark after every expression (the
 * arena and every other mark stay the caller's). NULL pp, types,
 * or symbols is rejected with NULL. A NULL interner is rejected
 * with NULL.
 */
SC_ExprEngine *sc_expr_create(SC_Preprocessor *pp,
                              SC_Interner *interner,
                              SC_TypeTable *types,
                              SC_SymbolTable *symbols,
                              SC_Selector *selector,
                              SC_Spool *spool,
                              SC_Arena *scratch);

/* Releases the engine. The engine owns no dynamic storage: its
 * stacks live inside the caller's scratch arena, and the CALLER
 * owns every rewind: each parse entry rewinds its own per
 * expression mark; the caller rewinds the arena itself when the
 * engine's lifetime ends. Borrowed singletons are untouched.
 * NULL is a no operation. */
void sc_expr_destroy(SC_ExprEngine *engine);

/*
 * Parses one C23 constant expression (a conditional expression
 * with constant operands; assignment and comma are diagnosed as
 * non constant at this entry, per C23 grammar). Consumes tokens
 * through the end of the expression and leaves the preprocessor
 * at the following token. See SC_ConstResult for the contract.
 */
SC_ConstResult sc_expr_parse_constant(SC_ExprEngine *engine);

/*
 * Parses one assignment expression in general mode (a selector
 * must be bound). Emits instructions for non constant reductions
 * and produces the expression value. Returns the value descriptor
 * and SC_OK, or SC_ERROR with the diagnostic already emitted
 * (unsupported construct, constraint violation, or type error),
 * or SC_OUT_OF_MEMORY. On SC_ERROR the engine latches the error
 * and emits nothing further for the expression, and the
 * preprocessor is positioned after the diagnosed construct
 * (bounded recovery inside the expression). A failed expression's
 * partial records are NOT rewound inside the engine: the caller
 * discards the whole spool at its own error boundary (design 4.9:
 * failed operations never publish partial state; in M5 the spool
 * is test scratch, in M6 the failed function's spool is
 * discarded whole).
 */
SC_Status sc_expr_parse_assignment(SC_ExprEngine *engine,
                                   SC_Value *out_value);

/*
 * Parses one full expression (assignment expressions joined by
 * the comma operator; design 2.3 lowest precedence). Values of
 * discarded left operands are released after their side effects;
 * the result is the rightmost value.
 */
SC_Status sc_expr_parse_expression(SC_ExprEngine *engine,
                                   SC_Value *out_value);

/*
 * Statistics for --stats (design 10.3): reductions constant
 * folded, reductions emitted to the selector, expressions parsed,
 * and the deepest operator stack seen (the arena growth evidence
 * for design 3.6).
 */
uint64_t sc_expr_stat_folded(const SC_ExprEngine *engine);
uint64_t sc_expr_stat_emitted(const SC_ExprEngine *engine);
uint64_t sc_expr_stat_expressions(const SC_ExprEngine *engine);
uint32_t sc_expr_stat_max_depth(const SC_ExprEngine *engine);

#endif
