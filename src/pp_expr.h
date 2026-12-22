#ifndef SPACEYC_PP_EXPR_H
#define SPACEYC_PP_EXPR_H

#include "scstd/base.h"
#include "token.h"

/*
 * Preprocessing integer-expression evaluation (design section 2.2,
 * "Preprocessor integer expressions").
 *
 * #if/#elif expressions use C preprocessing arithmetic, not the
 * compiler's typed evaluator: intmax_t/uintmax_t width (64-bit on
 * the initial LP64 target), explicit signed-complement arithmetic,
 * signed division/modulo truncation toward zero, full C operator
 * set through conditional-expression level, and the C23 6.10.1p4
 * rule for what survives macro expansion: every remaining
 * identifier AND keyword except the true and false keywords is
 * replaced by 0; true and false are C23 keywords and evaluate as
 * 1 and 0.
 *
 * All arithmetic is explicit-width on uint64_t with a signed flag
 * (two's complement, wrap defined by construction, not host
 * signed overflow). A division or remainder by zero on an
 * EVALUATED side of the expression is a diagnosed error. The
 * unevaluated sides of &&, ||, and ?: are parsed but not
 * evaluated; a division by zero there is suppressed per the
 * C23 conditional-inclusion model (matching established
 * implementations). A shift count that is negative or 64 or
 * greater on an EVALUATED side is a diagnosed error; the check on
 * an unevaluated side is suppressed the same way.
 *
 * The evaluator is iterative (explicit operand and operator stacks
 * in a caller-visible arena-backed workspace that grows with actual
 * expression nesting; checked arithmetic; no arbitrary fixed depth;
 * host recursion is forbidden per ACS 24.1 and design section 3.6).
 *
 * Spelling bytes: the spell resolver returns the bytes of each
 * pp-number, character-constant, and IDENTIFIER token. Identifier
 * spellings must resolve too: the `defined` diagnosis compares
 * them. The view is borrowed; the caller keeps the backing storage
 * (source mapping or directive line buffer) stable while the
 * evaluator consumes the token.
 *
 * Diagnostics: every evaluator diagnostic is emitted with the
 * failing token's location, resolved through the process-wide
 * source manager singleton (design section 4.10: identify the
 * source file and location where available). A token the manager
 * cannot locate (synthetic tokens, unmapped file ids) falls back
 * to the zeroed location; a failure tied to no token is located at
 * the most recent token.
 *
 * Identifier handling: after macro replacement each remaining
 * ordinary identifier evaluates as 0 (C23 6.10.1p4); an identifier
 * spelling `defined` that reaches the evaluator through macro
 * expansion is diagnosed as an error.
 */

typedef struct {
    uint64_t value;  /* two's-complement bits */
    bool     is_signed;
    bool     is_valid; /* false: a diagnostic was emitted OR the run
                          aborted silently for a resource reason
                          (arena growth failure, non-SC_OK token
                          source); value is 0 in both cases */
} SC_PpValue;

typedef struct SC_PpExpr SC_PpExpr;

/*
 * Creates an evaluator workspace. token_source is the callback the
 * evaluator uses to pull fully macro-expanded preprocessing tokens
 * for the expression (including the `defined` operator handled by
 * the caller layer before token delivery). spell resolves the
 * spelling bytes of pp-number, character-constant, and identifier
 * tokens; the borrowed views must stay valid while the evaluator
 * consumes their tokens. Returns NULL when token_source or spell is
 * NULL (both callbacks are required).
 *
 * Single-instance lifecycle: the module keeps one evaluator
 * instance. Creating while a previous evaluator is live destroys
 * the previous one first (mirroring the interner); the handle
 * argument of sc_pp_expr_destroy is ignored and the live instance
 * is released.
 */
typedef SC_Status (*SC_PpTokenSource)(void *user, SC_Token *out);
typedef SC_String (*SC_PpSpellingFn)(void *user, const SC_Token *token);

SC_PpExpr *sc_pp_expr_create(SC_PpTokenSource token_source, void *source_user,
                            SC_PpSpellingFn spell, void *spell_user);
void sc_pp_expr_destroy(SC_PpExpr *expr);

/*
 * Evaluates one complete controlling expression. The evaluator
 * pulls tokens through the token source until it reports the
 * end-of-expression sentinel (SC_TOKEN_EOF on the directive's
 * logical line). Returns the value; is_valid is false when a
 * diagnostic was emitted (division by zero, syntax error, constant
 * conversion) or when the evaluation aborted silently for a
 * resource reason (arena growth failure, non-SC_OK token source
 * status), and the value is 0 in both cases. Evaluating on a NULL
 * handle returns the invalid value without emitting a diagnostic.
 */
SC_PpValue sc_pp_expr_evaluate(SC_PpExpr *expr);

#endif
