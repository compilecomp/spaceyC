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
 * set through conditional-expression level, and the required
 * treatment of remaining identifiers (each becomes 0, including
 * `true`/`false` which are not keywords in pp-expressions before
 * C23's true/false handling — in C23 they evaluate as 1/0 via
 * their macro definitions when <stdbool.h> semantics apply; a bare
 * identifier that survives macro expansion is 0 per C23 6.10.1).
 *
 * All arithmetic is explicit-width on uint64_t with a signed flag
 * (two's complement, wrap defined by construction, not host
 * signed overflow). Division by zero is a diagnosed error.
 * Shift counts are masked per target width rules with range
 * checks per C constraints.
 *
 * The evaluator is iterative (explicit operand stack in a bounded
 * caller-owned workspace); recursion is forbidden (ACS 24.1).
 */

typedef struct {
    uint64_t value;  /* two's-complement bits */
    bool     is_signed;
    bool     is_valid; /* false: diagnostic already emitted */
} SC_PpValue;

typedef struct SC_PpExpr SC_PpExpr;

/*
 * Creates an evaluator workspace. token_source is the callback the
 * evaluator uses to pull fully macro-expanded preprocessing tokens
 * for the expression (including the `defined` operator handled by
 * the caller layer before token delivery).
 */
typedef SC_Status (*SC_PpTokenSource)(void *user, SC_Token *out);

SC_PpExpr *sc_pp_expr_create(SC_PpTokenSource token_source, void *user);
void sc_pp_expr_destroy(SC_PpExpr *expr);

/*
 * Evaluates one complete controlling expression. The evaluator
 * pulls tokens through the token source until it reports the
 * end-of-expression sentinel (SC_TOKEN_EOF on the directive's
 * logical line). Returns the value; is_valid is false when a
 * diagnostic was emitted (division by zero, syntax error).
 */
SC_PpValue sc_pp_expr_evaluate(SC_PpExpr *expr);

#endif
