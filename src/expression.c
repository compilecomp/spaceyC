/*
 * Expression engine: explicit stack precedence parsing, general
 * mode reductions, and the public entries of src/expression.h
 * (design sections 2.3, 2.4, 3.6; milestone M5).
 *
 * NO AST (design 2.3): parsing runs as precedence climbing over
 * two explicit arena grown stacks, the operator stack of ScExprOp
 * entries and the operand stack of SC_Value descriptors. No input
 * controlled nesting uses host recursion. Every reduction consumes
 * descriptors, folds constants through src/expression_const.c (the
 * C23 semantic layer), or invokes the online selector
 * (src/instruction_select.h) for non constant values, producing
 * one compact SC_Value (design 2.4). Nothing survives a completed
 * expression except the counters.
 *
 * TOKEN PROTOCOL (mirrors src/parser.c): the engine keeps one
 * lookahead token, pulled at parse entry; consuming overwrites it
 * with sc_pp_next. A successful parse consumes exactly through the
 * last expression token and leaves the preprocessor on the
 * following token. A diagnosed error latches, skips tokens up to
 * the expression's natural terminator (a semicolon, a depth zero
 * comma, or a depth zero closing bracket; the terminator itself is
 * not consumed), and returns SC_ERROR. The caller discards a
 * general mode spool at its own error boundary (the expression.h
 * contract).
 *
 * LIVE SET PROTOCOL: the operand stack below the values being
 * combined is the live set passed to every selector emission
 * (design 5.5.4: the descriptors are the occupancy authority); the
 * allocator may spill non kept entries and mutates the spilled
 * descriptors in place. Held values that span emissions (a
 * conditional operator's true arm across its false arm) stay on
 * the operand stack for exactly this reason.
 *
 * CONTROL FLOW GLUE (design 2.4): short circuit operators and the
 * conditional operator emit labels, branches, jumps, and merge
 * moves through the spool label API, sc_selector_emit_branch,
 * sc_selector_emit_jump, and sc_selector_emit_merge. In a decided
 * constant context the dead branch parses under dead branch
 * suppression (suppress_mode 2): no emission, and constant
 * folding undefined behavior diagnostics are swallowed
 * (sc_expr_diag_fold_ub) while constraint diagnostics still fire;
 * the GCC probes for this rule are recorded in
 * src/expression_internal.h.
 *
 * Documented M5 deviations (design 1.4, each diagnosed, never
 * silently approximated): function designators and calls, pointer
 * dereference, address of, pointer arithmetic, and pointer casts
 * (M7), subscript and member access (M7/M8), string literals,
 * compound literals, generic selection, and nullptr (M8),
 * floating operands (M9). In general mode the conditional operator
 * additionally requires identical arm types; mixed type arms are
 * diagnosed until the merge conversion milestone. In constant
 * contexts the full C23 conversion rules apply through the
 * constant layer.
 *
 * Module boundary (design 3.2): borrows the preprocessor,
 * interner, type table, symbol table, selector, spool, and a
 * caller owned scratch arena; owns only its counters and the two
 * stacks inside that arena. Diagnostics flow through sc_diag_emit;
 * wording matches src/parser.c.
 */

#include "expression_internal.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"

#include <stdckdint.h>
#include <stddef.h>

/* ---------------------------------------------------------------- */
/* Engine lifecycle                                                  */
/* ---------------------------------------------------------------- */

static SC_ExprEngine sc_expr_instance;

/*
 * Grows one stack by doubling inside the scratch arena (ACS 20.5:
 * growth accounts for old and new coexistence; the old live bytes
 * are copied and the arena mark rewinds the dead copy after the
 * expression completes). The byte count is computed with checked
 * arithmetic: a capacity whose element product overflows size_t
 * fails as SC_OUT_OF_MEMORY instead of wrapping into an undersized
 * allocation (design 3.6).
 */
static SC_Status stack_grow(SC_ExprEngine *e, void **base,
                            size_t *cap, size_t elem_size,
                            size_t align)
{
    size_t new_cap = *cap == 0u ? 16u : *cap * 2u;
    size_t new_bytes = 0u;
    void *grown;

    if (new_cap < *cap) {
        return SC_OUT_OF_MEMORY;
    }
    if (ckd_mul(&new_bytes, new_cap, elem_size)) {
        return SC_OUT_OF_MEMORY;
    }
    grown = sc_arena_alloc(e->scratch, new_bytes, align);
    if (grown == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    if (*base != NULL) {
        sc_memcpy(grown, *base, *cap * elem_size);
    }
    *base = grown;
    *cap = new_cap;
    return SC_OK;
}

SC_ExprEngine *sc_expr_create(SC_Preprocessor *pp,
                              SC_Interner *interner,
                              SC_TypeTable *types,
                              SC_SymbolTable *symbols,
                              SC_Selector *selector,
                              SC_Spool *spool,
                              SC_Arena *scratch)
{
    SC_ExprEngine *e = &sc_expr_instance;

    if (pp == NULL || interner == NULL || types == NULL
        || symbols == NULL || scratch == NULL) {
        return NULL;
    }
    if ((selector == NULL) != (spool == NULL)) {
        /* The header contract: both or neither. */
        return NULL;
    }
    e->pp = pp;
    e->interner = interner;
    e->types = types;
    e->symbols = symbols;
    e->selector = selector;
    e->spool = spool;
    e->scratch = scratch;
    e->typename_fn = NULL;
    e->typename_ctx = NULL;
    e->have_cur = false;
    e->seed_count = 0u;
    e->latched_error = false;
    e->constant_context = false;
    e->suppress_mode = 0u;
    e->ops = NULL;
    e->ops_count = 0u;
    e->ops_cap = 0u;
    e->vals = NULL;
    e->vals_count = 0u;
    e->vals_cap = 0u;
    e->depth_max = 0u;
    e->stat_folded = 0u;
    e->stat_emitted = 0u;
    e->stat_expressions = 0u;
    return e;
}

void sc_expr_destroy(SC_ExprEngine *e)
{
    if (e == NULL) {
        return;
    }
    /* The stacks live in the caller's scratch arena; the caller
     * owns every rewind: the parse entries rewind their own per
     * expression marks. Nothing here owns dynamic storage. */
}

SC_Status sc_expr_set_typename_parser(SC_ExprEngine *e,
                                      SC_TypeNameFn parse,
                                      void *context)
{
    if (e == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    e->typename_fn = parse;
    e->typename_ctx = context;
    return SC_OK;
}

uint64_t sc_expr_stat_folded(const SC_ExprEngine *e)
{
    return e == NULL ? 0u : e->stat_folded;
}

uint64_t sc_expr_stat_emitted(const SC_ExprEngine *e)
{
    return e == NULL ? 0u : e->stat_emitted;
}

uint64_t sc_expr_stat_expressions(const SC_ExprEngine *e)
{
    return e == NULL ? 0u : e->stat_expressions;
}

uint32_t sc_expr_stat_max_depth(const SC_ExprEngine *e)
{
    return e == NULL ? 0u : e->depth_max;
}

/* ---------------------------------------------------------------- */
/* Diagnostics and the token protocol                                */
/* ---------------------------------------------------------------- */

/*
 * Emits one error diagnostic at the token's location. A NULL
 * token anchors on the engine's current token (the constant
 * layer's folding diagnostics carry no operator token).
 */
/* Length of a C string (the diagnostics take literals). */
static size_t cstr_len(const char *s)
{
    size_t n = 0u;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

void sc_expr_diag_error(SC_ExprEngine *e, const SC_Token *tok,
                        const char *message)
{
    const SC_Token *anchor = tok != NULL ? tok : &e->cur;
    SC_SourceLocation loc;
    uint32_t line = 0u;
    uint32_t column = 0u;

    if (anchor->file_id != 0u) {
        (void)sc_pp_locate(e->pp, anchor->file_id,
                           anchor->offset, &line, &column);
    }
    loc.file_id = anchor->file_id;
    loc.line = line;
    loc.column = column;
    sc_diag_emit(SC_DIAG_ERROR, loc,
                 (SC_String){message, cstr_len(message)});
}

void sc_expr_diag_fold_ub(SC_ExprEngine *e, const char *message)
{
    if (e->suppress_mode == 2u) {
        /* Dead branch: the folding failure is swallowed; the
         * reduction substitutes a placeholder value. */
        return;
    }
    sc_expr_diag_error(e, NULL, message);
}

void sc_expr_diag_unsupported(SC_ExprEngine *e, const SC_Token *tok,
                              const char *what, const char *milestone)
{
    char buffer[128];
    size_t at = 0u;
    const char *parts[6];
    size_t lens[6];
    size_t i;

    parts[0] = "unsupported ";
    lens[0] = 12u;
    parts[1] = what;
    lens[1] = cstr_len(what);
    parts[2] = " until milestone ";
    lens[2] = 18u;
    parts[3] = milestone;
    lens[3] = cstr_len(milestone);
    parts[4] = " (spaceyC profile)";
    lens[4] = 18u;
    for (i = 0u; i < 5u; ++i) {
        size_t j;

        for (j = 0u; j < lens[i] && at + 1u < sizeof(buffer);
             ++j) {
            buffer[at] = parts[i][j];
            ++at;
        }
    }
    buffer[at] = '\0';
    sc_expr_diag_error(e, tok, buffer);
}

void sc_expr_advance(SC_ExprEngine *e)
{
    SC_Status status;

    if (e->seed_count > 0u) {
        /* Caller pre-pulled tokens are consumed first (the
         * declaration parser hands mid stream tokens over; the
         * expression.h sc_expr_seed contract). */
        e->cur = e->seed[0];
        if (e->seed_count == 2u) {
            e->seed[0] = e->seed[1];
        }
        --e->seed_count;
        e->have_cur = true;
        return;
    }
    status = sc_pp_next(e->pp, &e->cur);
    if (status != SC_OK) {
        e->have_cur = false;
        e->latched_error = true;
        return;
    }
    e->have_cur = true;
}

SC_Status sc_expr_seed(SC_ExprEngine *e, const SC_Token *first,
                       const SC_Token *second)
{
    if (e == NULL || first == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (e->seed_count != 0u) {
        return SC_INVALID_ARGUMENT;
    }
    e->seed[0] = *first;
    e->seed_count = 1u;
    if (second != NULL) {
        e->seed[1] = *second;
        e->seed_count = 2u;
    }
    return SC_OK;
}

bool sc_expr_take_leftover(SC_ExprEngine *e, SC_Token *out)
{
    if (e == NULL || out == NULL || !e->have_cur) {
        return false;
    }
    /* The lookahead token was pulled but never consumed by the
     * expression: it belongs to the caller now (the expression.h
     * contract; the preprocessor stands just past it). */
    *out = e->cur;
    e->have_cur = false;
    return true;
}

const SC_Token *sc_expr_peek(SC_ExprEngine *e)
{
    if (!e->have_cur) {
        sc_expr_advance(e);
    }
    return &e->cur;
}

SC_Status sc_expr_push_op(SC_ExprEngine *e, const ScExprOp *op)
{
    if (e->ops_count == e->ops_cap) {
        SC_Status status = stack_grow(e, (void **)&e->ops,
                                      &e->ops_cap, sizeof(ScExprOp),
                                      _Alignof(ScExprOp));

        if (status != SC_OK) {
            return status;
        }
    }
    e->ops[e->ops_count] = *op;
    ++e->ops_count;
    if (e->ops_count > (size_t)e->depth_max) {
        e->depth_max = (uint32_t)e->ops_count;
    }
    return SC_OK;
}

SC_Status sc_expr_push_val(SC_ExprEngine *e, const SC_Value *val)
{
    if (e->vals_count == e->vals_cap) {
        SC_Status status = stack_grow(e, (void **)&e->vals,
                                      &e->vals_cap, sizeof(SC_Value),
                                      _Alignof(SC_Value));

        if (status != SC_OK) {
            return status;
        }
    }
    e->vals[e->vals_count] = *val;
    ++e->vals_count;
    if (e->vals_count > (size_t)e->depth_max) {
        e->depth_max = (uint32_t)e->vals_count;
    }
    return SC_OK;
}

/*
 * Bounded error recovery: skip tokens until the expression's
 * natural terminator; the terminator is not consumed.
 */
void sc_expr_skip_to_end(SC_ExprEngine *e)
{
    uint32_t depth = 0u;

    e->latched_error = true;
    for (;;) {
        const SC_Token *tok = sc_expr_peek(e);

        if (tok->kind == SC_TOKEN_EOF) {
            return;
        }
        if (depth == 0u) {
            if (tok->kind == SC_TOKEN_SEMICOLON ||
                tok->kind == SC_TOKEN_COMMA) {
                return;
            }
            if (tok->kind == SC_TOKEN_RPAREN ||
                tok->kind == SC_TOKEN_RBRACKET ||
                tok->kind == SC_TOKEN_RBRACE) {
                return;
            }
        }
        if (tok->kind == SC_TOKEN_LPAREN ||
            tok->kind == SC_TOKEN_LBRACKET ||
            tok->kind == SC_TOKEN_LBRACE) {
            ++depth;
        } else if (tok->kind == SC_TOKEN_RPAREN ||
                   tok->kind == SC_TOKEN_RBRACKET ||
                   tok->kind == SC_TOKEN_RBRACE) {
            if (depth > 0u) {
                --depth;
            }
        }
        sc_expr_advance(e);
        if (!e->have_cur) {
            /* The preprocessor failed the pull (a hard source or
             * lexer error latches have_cur false): staying in the
             * loop would re-peek the stale token forever. */
            return;
        }
    }
}

/* ---------------------------------------------------------------- */
/* Value helpers                                                     */
/* ---------------------------------------------------------------- */

/* A placeholder value for suppressed dead branch results. */
static SC_Value val_placeholder_int(void)
{
    SC_Value v;

    v.type_id = SC_TYPE_ID_INT;
    v.kind = SC_LOC_IMMEDIATE;
    v.flags = 0u;
    v.reserved = 0u;
    v.location = -1;
    v.escape_value_node = SC_ESCAPE_NODE_NONE;
    v.object_node = SC_ESCAPE_NODE_NONE;
    v.u.scalar = 0u;
    return v;
}

/* An immediate zero of a type. */
static SC_Value val_zero(SC_ExprEngine *e, uint32_t type_id)
{
    SC_Value v = val_placeholder_int();

    v.type_id = type_id;
    if (sc_expr_type_unsigned(e, type_id)) {
        v.flags = SC_VALUE_UNSIGNED;
    }
    return v;
}

/* True when a token kind begins a type in a type name position. */
static bool tok_is_type_keyword(uint16_t kind)
{
    switch (kind) {
    case SC_TOKEN_KW_VOID:
    case SC_TOKEN_KW_CHAR:
    case SC_TOKEN_KW_SHORT:
    case SC_TOKEN_KW_INT:
    case SC_TOKEN_KW_LONG:
    case SC_TOKEN_KW_FLOAT:
    case SC_TOKEN_KW_DOUBLE:
    case SC_TOKEN_KW_SIGNED:
    case SC_TOKEN_KW_UNSIGNED:
    case SC_TOKEN_KW_BOOL:
    case SC_TOKEN_KW__BOOL:
    case SC_TOKEN_KW_STRUCT:
    case SC_TOKEN_KW_UNION:
    case SC_TOKEN_KW_ENUM:
    case SC_TOKEN_KW_CONST:
    case SC_TOKEN_KW_VOLATILE:
    case SC_TOKEN_KW_RESTRICT:
    case SC_TOKEN_KW_TYPEOF:
    case SC_TOKEN_KW_TYPEOF_UNQUAL:
    case SC_TOKEN_KW__ATOMIC:
    case SC_TOKEN_KW__BITINT:
    case SC_TOKEN_KW__COMPLEX:
    case SC_TOKEN_KW__DECIMAL32:
    case SC_TOKEN_KW__DECIMAL64:
    case SC_TOKEN_KW__DECIMAL128:
    case SC_TOKEN_KW__ALIGNAS:
    case SC_TOKEN_KW_ALIGNAS:
        return true;
    default:
        return false;
    }
}

/* True when the current token starts a type name (a type keyword
 * or a typedef name in the ordinary namespace, design 2.3). */
static bool starts_type(SC_ExprEngine *e)
{
    const SC_Token *tok = sc_expr_peek(e);
    SC_String spelling;
    uint32_t name_id;
    uint32_t symbol;

    if (tok_is_type_keyword(tok->kind)) {
        return true;
    }
    if (tok->kind != SC_TOKEN_IDENTIFIER) {
        return false;
    }
    if (sc_pp_spelling(e->pp, tok, &spelling) != SC_OK) {
        return false;
    }
    name_id = sc_interner_lookup(e->interner, spelling);
    if (name_id == 0u) {
        return false;
    }
    symbol = sc_symbol_lookup(e->symbols, SC_NS_ORDINARY, name_id);
    /* 0 is a valid record index; only the sentinel is unbound
     * (the review board found the 0 index wrongly rejected,
     * breaking the first declared typedef in every cast and
     * sizeof type name). */
    if (symbol == UINT32_MAX) {
        return false;
    }
    {
        const SC_Symbol *rec = sc_symbol_get(e->symbols, symbol);

        return rec != NULL && rec->kind == SC_SYMBOL_TYPEDEF;
    }
}

/*
 * Converts one descriptor to a target type through the selector
 * when it is register resident and the width changes (the MOVE
 * extension handshake: a widening MOVE selects MOVSX/MOVZX by the
 * source sign flag; a narrowing MOVE truncates).
 */
static SC_Status convert_value(SC_ExprEngine *e, uint32_t to_type,
                               const SC_Value *v, SC_Value *out)
{
    uint8_t from_width = sc_expr_type_width(e, v->type_id);
    uint8_t to_width = sc_expr_type_width(e, to_type);
    SC_Value work = *v;
    SC_Value merged;

    if (v->kind == SC_LOC_IMMEDIATE) {
        *out = sc_expr_const_convert(e, to_type, v);
        return SC_OK;
    }
    if (from_width == to_width) {
        work.type_id = to_type;
        work.flags &= (uint8_t)~SC_VALUE_UNSIGNED;
        if (sc_expr_type_unsigned(e, to_type)) {
            work.flags |= SC_VALUE_UNSIGNED;
        }
        *out = work;
        return SC_OK;
    }
    if (e->selector == NULL || e->suppress_mode == 1u) {
        /* Constant only engine or an unevaluated operand: the
         * type changes, no emission happens. */
        work.type_id = to_type;
        work.flags &= (uint8_t)~SC_VALUE_UNSIGNED;
        if (sc_expr_type_unsigned(e, to_type)) {
            work.flags |= SC_VALUE_UNSIGNED;
        }
        *out = work;
        return SC_OK;
    }
    {
        SC_Status status = sc_selector_emit(
            e->selector, SC_SEMOP_MOVE, to_type, to_width, &work,
            NULL, 0u, e->vals, e->vals_count, NULL, &merged);

        if (status != SC_OK) {
            return status;
        }
        e->stat_emitted = e->stat_emitted + 1u;
    }
    *out = merged;
    return SC_OK;
}

/*
 * Loads an lvalue descriptor to its promoted value type: narrow
 * objects load with sign or zero extension into the promoted
 * width (the LOAD rule set); the result is register resident.
 * Suppressed operands produce a type only descriptor.
 */
static SC_Status load_lvalue(SC_ExprEngine *e, const SC_Value *lv,
                             SC_Value *out)
{
    uint32_t promoted = sc_expr_promoted_type(e, lv->type_id);
    uint8_t width = sc_expr_type_width(e, promoted);
    SC_Value work = *lv;
    SC_Status status;

    work.flags &= (uint8_t)~SC_VALUE_LVALUE;
    if (sc_expr_type_unsigned(e, lv->type_id)) {
        work.flags |= SC_VALUE_UNSIGNED;
    } else {
        work.flags &= (uint8_t)~SC_VALUE_UNSIGNED;
    }
    if (e->suppress_mode != 0u || e->selector == NULL) {
        work.kind = SC_LOC_IMMEDIATE;
        work.type_id = promoted;
        work.u.scalar = 0u;
        work.location = -1;
        *out = work;
        return SC_OK;
    }
    status = sc_selector_emit(e->selector, SC_SEMOP_LOAD, promoted,
                              width, &work, NULL, 0u, e->vals,
                              e->vals_count, NULL, out);
    if (status != SC_OK) {
        return status;
    }
    e->stat_emitted = e->stat_emitted + 1u;
    return SC_OK;
}

/* Emits (or folds) one operation over one or two descriptors that
 * are already in their post conversion types; the live set is the
 * operand stack below the consumed values. */
static SC_Status emit_or_fold(SC_ExprEngine *e, SC_SemanticOp op,
                              uint32_t result_type,
                              const SC_Value *a, const SC_Value *b,
                              SC_Value *out, bool *ok)
{
    uint8_t width = sc_expr_type_width(e, result_type);
    bool was_error = false;

    *ok = true;
    if (a->kind == SC_LOC_IMMEDIATE
        && (b == NULL || b->kind == SC_LOC_IMMEDIATE)) {
        if (sc_expr_const_fold(e, op, result_type, a, b, out,
                               &was_error)) {
            e->stat_folded = e->stat_folded + 1u;
            return SC_OK;
        }
        if (was_error) {
            if (e->suppress_mode == 2u) {
                *out = val_placeholder_int();
                return SC_OK;
            }
            e->latched_error = true;
            return SC_ERROR;
        }
        /* A foldable op with a non constant operand class. */
        if (e->constant_context) {
            sc_expr_diag_error(e, NULL,
                               "expression is not an integer "
                               "constant expression");
            if (e->suppress_mode == 2u) {
                e->latched_error = false;
                *out = val_placeholder_int();
                return SC_OK;
            }
            e->latched_error = true;
            return SC_ERROR;
        }
    }
    if (e->selector == NULL) {
        sc_expr_diag_error(e, NULL,
                           "expression requires code generation "
                           "in a constant only context");
        e->latched_error = true;
        return SC_ERROR;
    }
    if (e->suppress_mode != 0u) {
        *out = val_placeholder_int();
        out->type_id = result_type;
        return SC_OK;
    }
    {
        SC_Status status = sc_selector_emit(
            e->selector, op, result_type, width, a, b, 0u, e->vals,
            e->vals_count, NULL, out);

        if (status != SC_OK) {
            e->latched_error = true;
            return status;
        }
        e->stat_emitted = e->stat_emitted + 1u;
    }
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Operator table                                                    */
/* ---------------------------------------------------------------- */

/* Binding powers (design 2.3; higher binds tighter). */
typedef enum {
    PR_COMMA = 1,
    PR_ASSIGN = 2,
    PR_COND = 3,
    PR_LOGOR = 4,
    PR_LOGAND = 5,
    PR_BITOR = 6,
    PR_BITXOR = 7,
    PR_BITAND = 8,
    PR_EQUAL = 9,
    PR_RELATIONAL = 10,
    PR_SHIFT = 11,
    PR_ADDITIVE = 12,
    PR_MUL = 13,
    PR_UNARY = 15,
    PR_POSTFIX = 16
} ExprPrec;

/* Binary token to precedence; 0 when the token is not binary. */
static uint8_t binop_prec(uint16_t kind)
{
    switch (kind) {
    case SC_TOKEN_COMMA: return PR_COMMA;
    case SC_TOKEN_ASSIGN:
    case SC_TOKEN_MULEQ:
    case SC_TOKEN_DIVEQ:
    case SC_TOKEN_MODEQ:
    case SC_TOKEN_ADDEQ:
    case SC_TOKEN_SUBEQ:
    case SC_TOKEN_LSHIFTEQ:
    case SC_TOKEN_RSHIFTEQ:
    case SC_TOKEN_ANDEQ:
    case SC_TOKEN_CARETEQ:
    case SC_TOKEN_PIPEEQ:
        return PR_ASSIGN;
    case SC_TOKEN_OROR: return PR_LOGOR;
    case SC_TOKEN_ANDAND: return PR_LOGAND;
    case SC_TOKEN_PIPE: return PR_BITOR;
    case SC_TOKEN_CARET: return PR_BITXOR;
    case SC_TOKEN_AMP: return PR_BITAND;
    case SC_TOKEN_EQ:
    case SC_TOKEN_NE: return PR_EQUAL;
    case SC_TOKEN_LT:
    case SC_TOKEN_GT:
    case SC_TOKEN_LE:
    case SC_TOKEN_GE: return PR_RELATIONAL;
    case SC_TOKEN_LSHIFT:
    case SC_TOKEN_RSHIFT: return PR_SHIFT;
    case SC_TOKEN_PLUS:
    case SC_TOKEN_MINUS: return PR_ADDITIVE;
    case SC_TOKEN_STAR:
    case SC_TOKEN_SLASH:
    case SC_TOKEN_PERCENT: return PR_MUL;
    default: return 0u;
    }
}

static bool tok_is_assign(uint16_t kind)
{
    return binop_prec(kind) == PR_ASSIGN;
}

/* The compound semantic op of a compound assignment token. */
static SC_SemanticOp assign_base_op(uint16_t kind)
{
    switch (kind) {
    case SC_TOKEN_MULEQ: return SC_SEMOP_MUL;
    case SC_TOKEN_DIVEQ: return SC_SEMOP_DIV;
    case SC_TOKEN_MODEQ: return SC_SEMOP_MOD;
    case SC_TOKEN_ADDEQ: return SC_SEMOP_ADD;
    case SC_TOKEN_SUBEQ: return SC_SEMOP_SUB;
    case SC_TOKEN_LSHIFTEQ: return SC_SEMOP_SHL;
    case SC_TOKEN_RSHIFTEQ: return SC_SEMOP_SHR;
    case SC_TOKEN_ANDEQ: return SC_SEMOP_AND;
    case SC_TOKEN_CARETEQ: return SC_SEMOP_XOR;
    case SC_TOKEN_PIPEEQ: return SC_SEMOP_OR;
    default: return SC_SEMOP_COUNT;
    }
}

/* ---------------------------------------------------------------- */
/* Reductions                                                        */
/* ---------------------------------------------------------------- */

/* Marks the operands as C23 6.3.2.1 modifiable lvalue failures. */
static bool lvalue_mutable(SC_ExprEngine *e, const SC_Value *lv)
{
    const SC_Type *rec = sc_type_get(e->types, lv->type_id);

    if ((lv->flags & SC_VALUE_LVALUE) == 0u) {
        sc_expr_diag_error(e, NULL, "expression is not an lvalue");
        return false;
    }
    if (rec != NULL
        && (rec->qualifiers & SC_TYPE_QUAL_CONST) != 0u) {
        sc_expr_diag_error(e, NULL,
                           "assignment of a read only object");
        return false;
    }
    return true;
}

/* Stores a value through an lvalue descriptor; result is the
 * stored value (C23 6.5.16). The STORE emission produces no
 * selector result descriptor (instruction_select.h: STORE is not
 * a result producing operation), so the engine publishes the
 * CONVERTED value itself: the assignment (and the increment
 * forms built on it) evaluates to the value stored through the
 * lvalue, in the lvalue's type. */
static SC_Status store_lvalue(SC_ExprEngine *e, const SC_Value *lv,
                              const SC_Value *value, SC_Value *out)
{
    uint8_t width = sc_expr_type_width(e, lv->type_id);
    SC_Value converted;

    if (convert_value(e, lv->type_id, value, &converted) != SC_OK) {
        return SC_ERROR;
    }
    if (e->suppress_mode != 0u || e->selector == NULL) {
        *out = converted;
        return SC_OK;
    }
    {
        SC_Status status = sc_selector_emit(
            e->selector, SC_SEMOP_STORE, lv->type_id, width,
            &converted, lv, 0u, e->vals, e->vals_count, NULL, out);

        if (status != SC_OK) {
            e->latched_error = true;
            return status;
        }
        e->stat_emitted = e->stat_emitted + 1u;
    }
    *out = converted;
    return SC_OK;
}

/*
 * Reduces the ++ and -- forms over one lvalue (prefix and
 * postfix): load once, add or subtract one in the promoted type,
 * convert back, store. The result is the new value for prefix and
 * the old value for postfix, both with the object's type.
 * Probe: gcc 14.2 -std=c23 reports the type of `c++` for a char c
 * as char through `_Generic(c++, char: 1, int: 2, default: 0)`.
 *
 * STACK LIFETIME (the live protocol): the lvalue is PEEKED at the
 * operand stack top, never popped up front. After the load its
 * slot is replaced in place by the loaded OLD value, which stays
 * in the live set across the ADD and the STORE emissions: the
 * postfix result still needs the old value after the store, so
 * its register must not be handed to either emission (the
 * allocator may instead spill the entry, mutating the slot in
 * place). The pop happens only after the store completes, and
 * the postfix result REREADS the slot so a spill mutation is
 * visible. The prefix result is the store's value (the new
 * value) and flows through the same push at the caller.
 */
static SC_Status reduce_incdec(SC_ExprEngine *e, uint16_t kind,
                               bool prefix, SC_Value *out)
{
    SC_Value lv;
    SC_Value old;
    SC_Value one;
    SC_Value added;
    SC_Value merged;
    SC_SemanticOp op =
        kind == SC_TOKEN_PLUSPLUS ? SC_SEMOP_ADD : SC_SEMOP_SUB;
    bool ok;

    if (e->vals_count == 0u) {
        e->latched_error = true;
        return SC_ERROR;
    }
    lv = e->vals[e->vals_count - 1u];
    if (!lvalue_mutable(e, &lv)) {
        e->latched_error = true;
        return SC_ERROR;
    }
    if (load_lvalue(e, &lv, &old) != SC_OK) {
        return SC_ERROR;
    }
    /* The old value is now the live stack top (not the lvalue):
     * every emission below sees it in the live array. */
    e->vals[e->vals_count - 1u] = old;
    one = val_zero(e, old.type_id);
    one.u.scalar = UINT64_C(1);
    if (emit_or_fold(e, op, old.type_id, &old, &one, &added,
                     &ok) != SC_OK
        || !ok) {
        return SC_ERROR;
    }
    if (store_lvalue(e, &lv, &added, &merged) != SC_OK) {
        return SC_ERROR;
    }
    /* The store completed: consume the held old value now. Reread
     * the slot first so any in place spill mutation is visible in
     * the postfix result. */
    old = e->vals[e->vals_count - 1u];
    --e->vals_count;
    if (prefix) {
        *out = merged; /* the new value */
    } else {
        old.type_id = lv.type_id;
        *out = old; /* the old value, the object's type */
    }
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* The conditional and short circuit machinery                      */
/* ---------------------------------------------------------------- */

/* Op flag additions (expression_internal.h documents the base). */
#define SC_OPF_COND_REG   ((uint8_t)1u << 4) /* register condition */
#define SC_OPF_DEAD_TRUE  ((uint8_t)1u << 5) /* dead arm markers  */
#define SC_OPF_DEAD_FALSE ((uint8_t)1u << 6)
#define SC_OPF_DECIDED    ((uint8_t)1u << 7) /* immediate decided */

/*
 * Builds the condition test for a value against zero and the
 * immediate zero operand, then calls the branch service. live is
 * the engine stack below the consumed condition.
 */
static SC_Status emit_zero_branch(SC_ExprEngine *e,
                                  SC_SemanticOp cmp, uint32_t type,
                                  uint8_t width, const SC_Value *v,
                                  uint32_t label)
{
    SC_Value zero = val_zero(e, type);
    SC_Status status;

    if (v->kind == SC_LOC_IMMEDIATE) {
        /* Folded conditions never reach the branch service; a
         * caller that routes one here is an engine bug. Latch so
         * the failed reduction cannot pass silently. */
        e->latched_error = true;
        return SC_ERROR;
    }
    status = sc_selector_emit_branch(e->selector, cmp,
                                     sc_expr_type_unsigned(e, type),
                                     width, v, &zero, label, e->vals,
                                     e->vals_count, NULL);
    if (status != SC_OK) {
        e->latched_error = true;
        return status;
    }
    e->stat_emitted = e->stat_emitted + 1u;
    return SC_OK;
}

/*
 * Reduces a decided or emitted short circuit operator. The entry
 * carries either SC_OPF_DECIDED (the left was immediate; aux_a
 * holds the decided result 0 or 1 and the right operand parsed
 * under dead branch suppression when decided) or SC_OPF_COND_REG
 * (the left tested against zero with a branch to the aux_a label;
 * aux_b holds the end label).
 */
static SC_Status reduce_shortcircuit(SC_ExprEngine *e,
                                     const ScExprOp *entry,
                                     uint16_t kind,
                                     const SC_Value *left,
                                     const SC_Value *right,
                                     SC_Value *out)
{
    bool is_and = kind == SC_TOKEN_ANDAND;
    SC_SemanticOp test = is_and ? SC_SEMOP_CMP_EQ
                                : SC_SEMOP_CMP_NE;

    (void)left; /* consumed by the push site's branch or decision */

    if ((entry->flags & SC_OPF_DECIDED) != 0u) {
        if ((entry->flags & SC_OPF_DEAD_TRUE) != 0u) {
            /* The right operand was dead: result is the decided
             * constant. Close the window the push site opened. */
            e->suppress_mode = entry->suppress_save;
            *out = val_placeholder_int();
            out->u.scalar = entry->aux_a != 0u ? UINT64_C(1)
                                               : UINT64_C(0);
            return SC_OK;
        }
        /* Live right: the result is (right != 0). */
        {
            SC_Value zero = val_zero(e, right->type_id);
            bool was_error = false;
            uint32_t rtype = SC_TYPE_ID_INT;

            if (right->kind == SC_LOC_IMMEDIATE) {
                if (sc_expr_const_fold(e, SC_SEMOP_CMP_NE, rtype,
                                       right, &zero, out,
                                       &was_error)) {
                    e->stat_folded = e->stat_folded + 1u;
                    return SC_OK;
                }
                if (was_error
                    && e->suppress_mode == 2u) {
                    *out = val_placeholder_int();
                    return SC_OK;
                }
                e->latched_error = true;
                return SC_ERROR;
            }
            bool ok = true;

            return emit_or_fold(e, SC_SEMOP_CMP_NE, rtype, right,
                                &zero, out, &ok);
        }
    }

    /* Register condition: the left branch already targeted the
     * false (or true) label; test the right, materialize the
     * result, and merge the constant under the target label. */
    {
        SC_Value result;
        SC_Value constant;
        uint32_t end_label = entry->aux_b;
        uint32_t target_label = entry->aux_a;
        SC_Status status;

        if (right->kind == SC_LOC_IMMEDIATE) {
            /* Fold the right test into the branch decision: a
             * constant right decides without a second branch. */
            bool nonzero = right->u.scalar != 0u;

            if (nonzero != (is_and ? false : true)) {
                /* The right satisfies the operator: fall through
                 * to the taken path; no branch is needed. */
            } else {
                status = sc_selector_emit_jump(e->selector,
                                               target_label);
                if (status != SC_OK) {
                    e->latched_error = true;
                    return SC_ERROR;
                }
                e->stat_emitted = e->stat_emitted + 1u;
            }
        } else {
            if (emit_zero_branch(e, test, right->type_id,
                                 sc_expr_type_width(
                                     e, sc_expr_promoted_type(
                                            e, right->type_id)),
                                 right, target_label) != SC_OK) {
                return SC_ERROR;
            }
        }

        /* The taken path materializes the operator's true value. */
        constant = val_zero(e, SC_TYPE_ID_INT);
        constant.u.scalar = is_and ? UINT64_C(1) : UINT64_C(0);
        status = sc_selector_emit(e->selector, SC_SEMOP_MOVE,
                                  SC_TYPE_ID_INT, 4u, &constant,
                                  NULL, 0u, e->vals, e->vals_count,
                                  NULL, &result);
        if (status != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        e->stat_emitted = e->stat_emitted + 1u;
        status = sc_selector_emit_jump(e->selector, end_label);
        if (status != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        e->stat_emitted = e->stat_emitted + 1u;
        if (sc_spool_label_here(e->spool, target_label)
            != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        {
            SC_Value zero_const = val_zero(e, SC_TYPE_ID_INT);

            zero_const.u.scalar = is_and ? UINT64_C(0)
                                         : UINT64_C(1);
            status = sc_selector_emit_merge(
                e->selector, &result, 4u, &zero_const, e->vals,
                e->vals_count, NULL, out);
            if (status != SC_OK) {
                e->latched_error = true;
                return SC_ERROR;
            }
            e->stat_emitted = e->stat_emitted + 1u;
        }
        if (sc_spool_label_here(e->spool, end_label) != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        out->type_id = SC_TYPE_ID_INT;
        out->flags = 0u;
        return SC_OK;
    }
}

/*
 * Reduces the conditional operator's COND_MID entry: three values
 * (false arm, true arm, condition) are consumed. The decided
 * (immediate condition) path returns the live arm's value with
 * dead branch suppression cleared. The register path merges the
 * false arm into the true arm's held location and closes the end
 * label. Mixed arm types in general mode are the documented M5
 * deviation: both arms must share one type id.
 */
static SC_Status reduce_conditional(SC_ExprEngine *e,
                                    const ScExprOp *entry,
                                    const SC_Value *cond,
                                    const SC_Value *true_v,
                                    const SC_Value *false_v,
                                    SC_Value *out)
{
    (void)cond; /* the condition was consumed at the '?' site */
    if ((entry->flags & SC_OPF_DECIDED) != 0u) {
        /* Close the suppression window the '?' site opened (the
         * saved mode: 0 at top level, or the enclosing window's
         * mode when the conditional is nested inside a sizeof
         * operand or a dead branch). */
        e->suppress_mode = entry->suppress_save;
        if ((entry->flags & SC_OPF_DEAD_TRUE) != 0u) {
            *out = *false_v;
        } else {
            *out = *true_v;
        }
        return SC_OK;
    }
    if (true_v->type_id != false_v->type_id) {
        sc_expr_diag_unsupported(e, NULL,
                                 "conditional operator with mixed "
                                 "operand types",
                                 "M6");
        e->latched_error = true;
        return SC_ERROR;
    }
    {
        SC_Value merged;
        SC_Status status = sc_selector_emit_merge(
            e->selector, true_v,
            sc_expr_type_width(e, true_v->type_id), false_v,
            e->vals, e->vals_count, NULL, &merged);

        if (status != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        e->stat_emitted = e->stat_emitted + 1u;
        if (sc_spool_label_here(e->spool, entry->aux_b) != SC_OK) {
            e->latched_error = true;
            return SC_ERROR;
        }
        merged.type_id = true_v->type_id;
        merged.flags &= (uint8_t)~SC_VALUE_LVALUE;
        *out = merged;
        return SC_OK;
    }
}

/* ---------------------------------------------------------------- */
/* The reducer                                                       */
/* ---------------------------------------------------------------- */

/* Pops one value from the operand stack. */
static bool pop_val(SC_ExprEngine *e, SC_Value *out)
{
    if (e->vals_count == 0u) {
        return false;
    }
    *out = e->vals[e->vals_count - 1u];
    --e->vals_count;
    return true;
}

/*
 * Reduces one operator entry. The entry is popped by the caller
 * after this returns SC_OK; on SC_ERROR the error is latched and
 * the caller stops.
 */
static SC_Status reduce_one(SC_ExprEngine *e, ScExprOp *op)
{
    SC_Value a;
    SC_Value b;
    SC_Value result;
    bool ok;

    if ((op->flags & SC_OPF_PREFIX) != 0u) {
        /* Prefix forms: the ambiguous '+', '-', '++', and '--'
         * token kinds are prefix exactly when the entry carries
         * the prefix flag; their binary forms fall through the
         * switch below through the generic binary default. */
        switch (op->token_kind) {
        case SC_XOP_CAST: {
        const SC_Type *rec = sc_type_get(e->types, op->aux_a);

        if (!pop_val(e, &a)) {
            e->latched_error = true;
            return SC_ERROR;
        }
        if (rec == NULL) {
            e->latched_error = true;
            return SC_ERROR;
        }
        if (rec->kind == SC_TYPE_POINTER) {
            sc_expr_diag_unsupported(e, NULL,
                                     "pointer cast", "M7");
            e->latched_error = true;
            return SC_ERROR;
        }
        if (rec->kind == SC_TYPE_FLOAT) {
            sc_expr_diag_unsupported(e, NULL,
                                     "floating cast", "M9");
            e->latched_error = true;
            return SC_ERROR;
        }
        if (rec->kind == SC_TYPE_VOID) {
            /* The cast evaluates its operand and discards the
             * value (C23 6.5.4). The result is a void typed
             * placeholder; using it is a later diagnostic's
             * business. */
            result = val_placeholder_int();
            result.type_id = op->aux_a;
            result.flags = 0u;
            break;
        }
        if (!sc_expr_type_integer(e, a.type_id)) {
            sc_expr_diag_error(e, NULL,
                               "cast of a non integer operand");
            e->latched_error = true;
            return SC_ERROR;
        }
        {
            uint32_t promoted = sc_expr_promoted_type(
                e, a.type_id);
            SC_Value promoted_val;

            if (convert_value(e, promoted, &a, &promoted_val)
                != SC_OK) {
                return SC_ERROR;
            }
            if (convert_value(e, op->aux_a, &promoted_val,
                              &result) != SC_OK) {
                return SC_ERROR;
            }
        }
        break;
    }
    case SC_TOKEN_MINUS:
    case SC_TOKEN_TILDE: {
        SC_SemanticOp sem = sc_expr_unop_semantic(op->token_kind);
        uint32_t promoted;

        if (e->vals_count == 0u) {
            e->latched_error = true;
            return SC_ERROR;
        }
        /* Peek, load and convert in place, consume at emission:
         * the descriptor stays in the live array while any
         * emitted move can spill it (the mutation contract). */
        a = e->vals[e->vals_count - 1u];
        if (a.kind == SC_LOC_MEMORY) {
            if (load_lvalue(e, &a, &a) != SC_OK) {
                return SC_ERROR;
            }
            e->vals[e->vals_count - 1u] = a;
        }
        promoted = sc_expr_promoted_type(e, a.type_id);
        {
            SC_Value conv;

            if (convert_value(e, promoted, &a, &conv) != SC_OK) {
                return SC_ERROR;
            }
            a = conv;
            e->vals[e->vals_count - 1u] = conv;
        }
        --e->vals_count;
        if (emit_or_fold(e, sem, promoted, &a, NULL, &result,
                         &ok) != SC_OK
            || !ok) {
            return SC_ERROR;
        }
        break;
    }
    case SC_TOKEN_BANG: {
        uint32_t promoted;
        SC_Value zero;

        if (e->vals_count == 0u) {
            e->latched_error = true;
            return SC_ERROR;
        }
        a = e->vals[e->vals_count - 1u];
        if (!sc_expr_type_integer(e, a.type_id)) {
            /* C23 6.5.3.3: the operand of '!' must have scalar
             * type; the M5 scalar surface is the integer kinds
             * (pointers arrive with M7). Probe: gcc rejects
             * `!(void)0` ("invalid use of void expression"). */
            sc_expr_diag_error(e, NULL,
                               "the operand of '!' must have "
                               "a scalar type");
            e->latched_error = true;
            return SC_ERROR;
        }
        if (a.kind == SC_LOC_MEMORY) {
            if (load_lvalue(e, &a, &a) != SC_OK) {
                return SC_ERROR;
            }
            e->vals[e->vals_count - 1u] = a;
        }
        promoted = sc_expr_promoted_type(e, a.type_id);
        {
            SC_Value conv;

            if (convert_value(e, promoted, &a, &conv) != SC_OK) {
                return SC_ERROR;
            }
            a = conv;
            e->vals[e->vals_count - 1u] = conv;
        }
        --e->vals_count;
        zero = val_zero(e, promoted);
        if (emit_or_fold(e, SC_SEMOP_CMP_EQ, SC_TYPE_ID_INT, &a,
                         &zero, &result, &ok) != SC_OK
            || !ok) {
            return SC_ERROR;
        }
        break;
    }
        case SC_TOKEN_PLUS: {
            uint32_t promoted;

            if (e->vals_count == 0u) {
                e->latched_error = true;
                return SC_ERROR;
            }
            a = e->vals[e->vals_count - 1u];
            if (a.kind == SC_LOC_MEMORY) {
                if (load_lvalue(e, &a, &a) != SC_OK) {
                    return SC_ERROR;
                }
                e->vals[e->vals_count - 1u] = a;
            }
            promoted = sc_expr_promoted_type(e, a.type_id);
            {
                SC_Value conv;

                if (convert_value(e, promoted, &a, &conv)
                    != SC_OK) {
                    return SC_ERROR;
                }
                result = conv;
            }
            --e->vals_count;
            break;
        }
        case SC_TOKEN_PLUSPLUS:
        case SC_TOKEN_MINUSMINUS: {
            /* reduce_incdec owns the operand stack slot: it peeks
             * the lvalue, keeps the loaded old value live across
             * the ADD and STORE, and pops it itself (the postfix
             * result is the old value, the prefix result the new
             * one; both reach the common push below). */
            if (reduce_incdec(e, op->token_kind, true, &result)
                != SC_OK) {
                return SC_ERROR;
            }
            break;
        }
        case SC_XOP_SIZEOF_T: {
            /* The expression form: the operand parsed
             * unevaluated; only its type matters (design 2.4).
             * Close the suppression window the operand entry
             * opened: restore the mode that surrounded the
             * sizeof (0 at top level, or the enclosing window's
             * mode when the sizeof is nested inside another
             * unevaluated operand or a dead branch). */
            if (!pop_val(e, &a)) {
                e->latched_error = true;
                return SC_ERROR;
            }
            e->suppress_mode = op->suppress_save;
            if (!sc_type_is_complete(e->types, a.type_id)) {
                sc_expr_diag_error(e, NULL,
                                   "sizeof of an incomplete "
                                   "type");
                e->latched_error = true;
                return SC_ERROR;
            }
            result = val_zero(e, SC_TYPE_ID_ULONG);
            result.u.scalar = sc_expr_type_width(e, a.type_id);
            {
                const SC_Type *rec = sc_type_get(e->types,
                                                 a.type_id);

                if (rec != NULL) {
                    result.u.scalar = rec->size;
                }
            }
            break;
        }
        default:
            e->latched_error = true;
            return SC_ERROR;
        }
    } else {
    switch (op->token_kind) {
    case SC_TOKEN_ANDAND:
    case SC_TOKEN_OROR: {
        /*
         * Pop count by mode: a DECIDED entry kept its left
         * value on the operand stack (the decided constant plus
         * the right operand); a COND_REG entry consumed the left
         * at its push site (the branch tested it), so only the
         * right operand remains. The reducer ignores the left
         * either way (it was consumed by the decision or the
         * branch); the placeholder keeps the call shape stable.
         */
        if ((op->flags & SC_OPF_COND_REG) != 0u) {
            if (!pop_val(e, &b)) {
                e->latched_error = true;
                return SC_ERROR;
            }
            a = val_placeholder_int();
        } else {
            if (!pop_val(e, &b) || !pop_val(e, &a)) {
                e->latched_error = true;
                return SC_ERROR;
            }
        }
        if (reduce_shortcircuit(e, op, op->token_kind, &a, &b,
                                &result) != SC_OK) {
            return SC_ERROR;
        }
        /* Fall through to the common result push: the short
         * circuit reducer fills result but must not bypass the
         * push (the driver probe found the unbalanced stack). */
        break;
    }
    case SC_XOP_COND_MID: {
        SC_Value false_v;
        SC_Value true_v;
        SC_Value cond;
        ScExprOp cond_entry;

        /*
         * The COND_MID entry is still on the operator stack (the
         * caller pops it AFTER this reduction), so the COND
         * entry sits ONE BELOW it: ops_count - 2u. Reading
         * ops_count - 1u returned the COND_MID entry itself and
         * latched every conditional expression silently (the W5
         * review blocker).
         */
        if (e->ops_count < 2u) {
            e->latched_error = true;
            return SC_ERROR;
        }
        cond_entry = e->ops[e->ops_count - 2u];
        if (cond_entry.token_kind != SC_XOP_COND) {
            e->latched_error = true;
            return SC_ERROR;
        }
        /*
         * Pop count by mode: a decided condition keeps its value
         * on the stack (condition, true arm, false arm); a
         * register condition was consumed by its branch at the
         * '?' site (the two arms only).
         */
        if ((cond_entry.flags & SC_OPF_DECIDED) != 0u) {
            if (!pop_val(e, &false_v) || !pop_val(e, &true_v)
                || !pop_val(e, &cond)) {
                e->latched_error = true;
                return SC_ERROR;
            }
            if (reduce_conditional(e, &cond_entry, &cond,
                                   &true_v, &false_v, &result)
                != SC_OK) {
                return SC_ERROR;
            }
        } else {
            /*
             * Register condition: the two arms stay PEEKED on the
             * operand stack (the false arm on top, the true arm
             * below it) so the merge service and every emission
             * below see them in the live array (the peek
             * protocol). The true arm was HELD at the ':' site,
             * BEFORE the jump over the false arm: it is already
             * the merge location here (a register, or a spill
             * slot if the false arm's emissions spilled it in
             * place through the live array; the merge service
             * takes both).
             */
            if (e->vals_count < 2u) {
                e->latched_error = true;
                return SC_ERROR;
            }
            false_v = e->vals[e->vals_count - 1u];
            true_v = e->vals[e->vals_count - 2u];
            cond = val_placeholder_int();
            if (reduce_conditional(e, &cond_entry, &cond,
                                   &true_v, &false_v, &result)
                != SC_OK) {
                return SC_ERROR;
            }
            /* The merge consumed both arms. */
            e->vals_count -= 2u;
        }
        /* The caller pops COND_MID; the COND entry goes with it:
         * both belong to one operator. */
        e->ops_count -= 1u;
        break;
    }
    case SC_TOKEN_COMMA: {
        if (!pop_val(e, &b) || !pop_val(e, &a)) {
            e->latched_error = true;
            return SC_ERROR;
        }
        result = b; /* the left operand's value is discarded */
        break;
    }
    case SC_TOKEN_ASSIGN: {
        if (!pop_val(e, &b) || !pop_val(e, &a)) {
            e->latched_error = true;
            return SC_ERROR;
        }
        if (!lvalue_mutable(e, &a)) {
            e->latched_error = true;
            return SC_ERROR;
        }
        if (b.kind == SC_LOC_MEMORY) {
            /*
             * Load a bare lvalue rhs before the store: the
             * STORE emission reports no result descriptor, so
             * the engine publishes the CONVERTED value as the
             * assignment's result (C23 6.5.16) — and the
             * register resident load is the descriptor that can
             * carry that value (a raw lvalue would leak the
             * object's address as the expression's value).
             */
            SC_Value loaded;

            if (load_lvalue(e, &b, &loaded) != SC_OK) {
                return SC_ERROR;
            }
            b = loaded;
        }
        if (store_lvalue(e, &a, &b, &result) != SC_OK) {
            return SC_ERROR;
        }
        break;
    }
    default: {
        /* The binary arithmetic, bitwise, shift, comparison, and
         * compound assignment operators. */
        SC_SemanticOp sem;
        uint32_t type_a;
        uint32_t type_b;
        uint32_t result_type;

        if (tok_is_assign(op->token_kind)) {
            SC_Value rhs;
            SC_Value loaded;

            if (e->vals_count < 2u) {
                e->latched_error = true;
                return SC_ERROR;
            }
            /* Peek both: the rhs register value stays in the
             * live array while the lvalue load and both
             * conversions emit (the mutation contract). */
            a = e->vals[e->vals_count - 2u];
            rhs = e->vals[e->vals_count - 1u];
            if (!lvalue_mutable(e, &a)) {
                e->latched_error = true;
                return SC_ERROR;
            }
            if (load_lvalue(e, &a, &loaded) != SC_OK) {
                return SC_ERROR;
            }
            e->vals[e->vals_count - 2u] = loaded;
            rhs = e->vals[e->vals_count - 1u]; /* reread */
            type_a = sc_expr_promoted_type(e, loaded.type_id);
            type_b = sc_expr_promoted_type(e, rhs.type_id);
            result_type = sc_expr_common_type(e, type_a,
                                              type_b);
            {
                SC_Value conv;

                if (convert_value(e, result_type, &loaded,
                                  &conv) != SC_OK) {
                    return SC_ERROR;
                }
                loaded = conv;
                e->vals[e->vals_count - 2u] = conv;
                if (convert_value(e, result_type, &rhs, &conv)
                    != SC_OK) {
                    return SC_ERROR;
                }
                rhs = conv;
                e->vals[e->vals_count - 1u] = conv;
                loaded = e->vals[e->vals_count - 2u]; /* reread */
            }
            e->vals_count -= 2u; /* both consumed */
            sem = assign_base_op(op->token_kind);
            if (op->token_kind == SC_TOKEN_RSHIFTEQ
                && !sc_expr_type_unsigned(e, result_type)) {
                sem = SC_SEMOP_SAR;
            }
            {
                bool ok2;

                if (emit_or_fold(e, sem, result_type, &loaded,
                                 &rhs, &result, &ok2) != SC_OK
                    || !ok2) {
                    return SC_ERROR;
                }
            }
            if (store_lvalue(e, &a, &result, &result) != SC_OK) {
                return SC_ERROR;
            }
            break;
        }

        sem = sc_expr_binop_semantic(op->token_kind);
        if (sem == SC_SEMOP_COUNT) {
            e->latched_error = true;
            return SC_ERROR;
        }
        if (e->vals_count < 2u) {
            e->latched_error = true;
            return SC_ERROR;
        }
        /*
         * Peek both operands. Loads and conversions run while
         * both descriptors are still on the operand stack: the
         * live set passed to every allocator request then
         * contains the other operand's register, so a load can
         * never be granted a register that a pending operand
         * holds (the in place spill mutation contract requires
         * spillable values to stay in the live array as well).
         * The operands are consumed only at the operation
         * emission.
         */
        a = e->vals[e->vals_count - 2u];
        b = e->vals[e->vals_count - 1u];
        if (a.kind == SC_LOC_MEMORY) {
            if (load_lvalue(e, &a, &a) != SC_OK) {
                return SC_ERROR;
            }
            e->vals[e->vals_count - 2u] = a;
        }
        if (b.kind == SC_LOC_MEMORY) {
            if (load_lvalue(e, &b, &b) != SC_OK) {
                return SC_ERROR;
            }
            e->vals[e->vals_count - 1u] = b;
            /* B's load may have spilled A in place: reread A's
             * descriptor from the live array (the mutation
             * contract). */
            a = e->vals[e->vals_count - 2u];
        }
        type_a = sc_expr_promoted_type(e, a.type_id);
        type_b = sc_expr_promoted_type(e, b.type_id);
        if (sem == SC_SEMOP_SHL || sem == SC_SEMOP_SHR
            || sem == SC_SEMOP_SAR) {
            /* The shift result takes the promoted left operand
             * (C23 6.5.9); the count only promotes. */
            result_type = type_a;
            if (sem == SC_SEMOP_SHR
                && !sc_expr_type_unsigned(e, type_a)) {
                sem = SC_SEMOP_SAR;
            }
        } else {
            result_type = sc_expr_common_type(e, type_a,
                                              type_b);
        }
        {
            SC_Value conv;

            if (convert_value(e, type_a, &a, &conv) != SC_OK) {
                return SC_ERROR;
            }
            a = conv;
            e->vals[e->vals_count - 2u] = conv;
            if (convert_value(e, type_b, &b, &conv) != SC_OK) {
                return SC_ERROR;
            }
            b = conv;
            e->vals[e->vals_count - 1u] = conv;
            /* B's conversion may have spilled A: reread. */
            a = e->vals[e->vals_count - 2u];
        }
        e->vals_count -= 2u;
        if (emit_or_fold(e, sem, result_type, &a, &b, &result,
                         &ok) != SC_OK
            || !ok) {
            return SC_ERROR;
        }
        if (sem >= SC_SEMOP_CMP_LT && sem <= SC_SEMOP_CMP_NE) {
            result.type_id = SC_TYPE_ID_INT;
            result.flags = 0u;
        }
        break;
    }
    }

    } /* end binary chain */

    if (sc_expr_push_val(e, &result) != SC_OK) {
        return SC_OUT_OF_MEMORY;
    }
    return SC_OK;
}

/*
 * True when an entry participates in precedence reduction. Group,
 * start, and the conditional's '?' marker wait for their own
 * closers.
 */
static bool op_reducible(const ScExprOp *op)
{
    return op->token_kind != SC_XOP_START
        && op->token_kind != SC_XOP_GROUP
        && op->token_kind != SC_XOP_COND;
}

/*
 * Reduces while the top operator binds tight enough for an
 * incoming operator of the given precedence: left associative
 * incoming operators reduce ties, right associative ones do not
 * (design 2.3's associativity rules).
 */
static SC_Status reduce_by_prec(SC_ExprEngine *e, uint8_t prec,
                                bool left_assoc)
{
    while (e->ops_count > 0u) {
        ScExprOp *top = &e->ops[e->ops_count - 1u];

        if (!op_reducible(top)) {
            break;
        }
        if ((top->flags & SC_OPF_GROUP_HELD) != 0u) {
            /* A group held prefix operator (the paren form
             * sizeof) completes only at its group's close: its
             * operand is the FULL parenthesized expression
             * (C23 6.5.3), so a precedence reduce must stop
             * below it (reducing here computed sizeof of the
             * first embedded operand and closed the unevaluated
             * window early, the nested suppression bug). */
            break;
        }
        if (top->precedence < prec) {
            break;
        }
        if (top->precedence == prec && !left_assoc) {
            break;
        }
        if (reduce_one(e, top) != SC_OK) {
            return SC_ERROR;
        }
        --e->ops_count;
        if (e->latched_error) {
            return SC_ERROR;
        }
    }
    return e->latched_error ? SC_ERROR : SC_OK;
}

/* Reduces every reducible operator above a marker entry. */
static SC_Status reduce_above(SC_ExprEngine *e, uint16_t marker)
{
    while (e->ops_count > 0u) {
        ScExprOp *top = &e->ops[e->ops_count - 1u];

        if (top->token_kind == marker) {
            break;
        }
        if (!op_reducible(top)) {
            /* A group or a bare conditional marker above us: the
             * expression is malformed (an unclosed paren, or a
             * '?' without a ':'). */
            if (marker == SC_XOP_START) {
                if (top->token_kind == SC_XOP_GROUP) {
                    sc_expr_diag_error(e, NULL,
                                       "expected ')' before the "
                                       "end of the expression");
                } else {
                    sc_expr_diag_error(e, NULL,
                                       "expected ':' to match "
                                       "'?'");
                }
                e->latched_error = true;
                return SC_ERROR;
            }
            break;
        }
        if (reduce_one(e, top) != SC_OK) {
            return SC_ERROR;
        }
        --e->ops_count;
        if (e->latched_error) {
            return SC_ERROR;
        }
    }
    return e->latched_error ? SC_ERROR : SC_OK;
}

/* Reduces the true arm of a conditional: everything above the
 * conditional marker. */
static SC_Status reduce_to_cond(SC_ExprEngine *e)
{
    while (e->ops_count > 0u) {
        ScExprOp *top = &e->ops[e->ops_count - 1u];

        if (top->token_kind == SC_XOP_COND) {
            break;
        }
        if (!op_reducible(top)) {
            break;
        }
        if (reduce_one(e, top) != SC_OK) {
            return SC_ERROR;
        }
        --e->ops_count;
        if (e->latched_error) {
            return SC_ERROR;
        }
    }
    return e->latched_error ? SC_ERROR : SC_OK;
}

/* ---------------------------------------------------------------- */
/* The parse core                                                    */
/* ---------------------------------------------------------------- */

typedef enum {
    ENTRY_ASSIGNMENT = 0,
    ENTRY_EXPRESSION = 1,
    ENTRY_CONSTANT = 2
} ExprEntry;

/*
 * One parse pass over the token stream. Returns SC_OK with the
 * single result value in *out, or SC_ERROR with the diagnostic
 * emitted and recovery performed.
 */
static SC_Status parse_once(SC_ExprEngine *e, ExprEntry entry,
                            SC_Value *out)
{
    ScExprOp start;
    bool expect_operand = true;
    bool first_token = true;

    start.token_kind = SC_XOP_START;
    start.precedence = 0u;
    start.flags = SC_OPF_NONE;
    start.suppress_save = 0u;
    start.file_id = 0u;
    start.offset = 0u;
    start.aux_a = 0u;
    start.aux_b = 0u;
    if (sc_expr_push_op(e, &start) != SC_OK) {
        return SC_OUT_OF_MEMORY;
    }

    for (;;) {
        const SC_Token *tok = sc_expr_peek(e);
        uint16_t kind = tok->kind;

        if (e->latched_error && !first_token) {
            /* Recovery completed elsewhere; stop cleanly. */
            break;
        }
        if (first_token) {
            first_token = false;
        }

        if (kind == SC_TOKEN_EOF) {
            if (expect_operand) {
                sc_expr_diag_error(e, tok,
                                   "expected an expression");
                e->latched_error = true;
                break;
            }
            break;
        }

        if (expect_operand) {
            /* Primary and prefix forms. */
            switch (kind) {
            case SC_TOKEN_PP_NUMBER:
            case SC_TOKEN_CHAR_CONST: {
                SC_Value v;

                if (sc_expr_const_literal(e, tok, &v) != SC_OK) {
                    e->latched_error = true;
                    break;
                }
                if (sc_expr_push_val(e, &v) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = false;
                break;
            }
            case SC_TOKEN_KW_TRUE:
            case SC_TOKEN_KW_FALSE: {
                SC_Value v;

                if (sc_expr_const_bool(
                        e, kind == SC_TOKEN_KW_TRUE, &v)
                    != SC_OK) {
                    e->latched_error = true;
                    break;
                }
                if (sc_expr_push_val(e, &v) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = false;
                break;
            }
            case SC_TOKEN_IDENTIFIER: {
                SC_Value v;
                SC_String spelling;
                uint32_t name_id;
                uint32_t symbol;
                const SC_Symbol *rec;

                if (sc_pp_spelling(e->pp, tok, &spelling)
                    != SC_OK) {
                    e->latched_error = true;
                    break;
                }
                name_id = sc_interner_lookup(e->interner,
                                             spelling);
                symbol = name_id == 0u
                             ? UINT32_MAX
                             : sc_symbol_lookup(e->symbols,
                                                SC_NS_ORDINARY,
                                                name_id);
                rec = symbol == UINT32_MAX
                          ? NULL
                          : sc_symbol_get(e->symbols, symbol);
                if (rec == NULL) {
                    sc_expr_diag_error(e, tok,
                                       "undeclared identifier");
                    e->latched_error = true;
                    break;
                }
                if (rec->kind == SC_SYMBOL_TYPEDEF) {
                    sc_expr_diag_error(
                        e, tok,
                        "unexpected type name in an expression");
                    e->latched_error = true;
                    break;
                }
                if (rec->kind == SC_SYMBOL_FUNCTION) {
                    sc_expr_diag_unsupported(
                        e, tok,
                        "function designator", "M6");
                    e->latched_error = true;
                    break;
                }
                if (rec->kind == SC_SYMBOL_ENUMERATOR) {
                    sc_expr_diag_unsupported(
                        e, tok, "enumeration constant", "M8");
                    e->latched_error = true;
                    break;
                }
                /* An object: the lvalue descriptor (RIP relative
                 * symbolic addressing; the relocation kind is the
                 * M5 placeholder until the object writer). */
                v.type_id = rec->type_id;
                v.kind = SC_LOC_MEMORY;
                v.flags = SC_VALUE_LVALUE;
                if (sc_expr_type_unsigned(e, rec->type_id)) {
                    v.flags |= SC_VALUE_UNSIGNED;
                }
                v.reserved = 0u;
                v.location = -1;
                v.escape_value_node = SC_ESCAPE_NODE_NONE;
                v.object_node = SC_ESCAPE_NODE_NONE;
                v.u.mem.kind = SC_OPERAND_MEMORY;
                v.u.mem.width = sc_expr_type_width(e,
                                                   rec->type_id);
                v.u.mem.reg = 0u;
                v.u.mem.scale = 0u;
                v.u.mem.base = 0u;
                v.u.mem.index = 0u;
                v.u.mem.segment = 0u;
                v.u.mem.flags = SC_OPERAND_MEM_RIP;
                /* Symbol operands carry the record index plus
                 * one: 0 is reserved for the absolute form in the
                 * relocation union, and symbol indices start at
                 * 0 (the wave 5 review input found the collision;
                 * the writer decodes with the same offset). */
                /* The MEMORY operand's relocation union carries
                 * the symbol reference (the bare SYMBOL operand
                 * kind is for direct symbol slots, not memory
                 * loads; the spool's operand validation pins the
                 * split). */
                v.u.mem.value.memory.symbol_id = symbol + 1u;
                v.u.mem.value.memory.displacement = 0;
                v.u.mem.value.memory.relocation_kind = 0u;
                if (sc_expr_push_val(e, &v) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = false;
                break;
            }
            case SC_TOKEN_STRING_CONST:
                sc_expr_diag_unsupported(e, tok,
                                         "string literal", "M8");
                e->latched_error = true;
                break;
            case SC_TOKEN_KW_NULLPTR:
                sc_expr_diag_unsupported(e, tok, "nullptr", "M8");
                e->latched_error = true;
                break;
            case SC_TOKEN_KW__GENERIC:
                sc_expr_diag_unsupported(e, tok,
                                         "generic selection", "M8");
                e->latched_error = true;
                break;
            case SC_TOKEN_LPAREN: {
                uint32_t type_id = 0u;
                ScExprOp op;

                /*
                 * Consume the '(' FIRST: the cast versus group
                 * decision must look at the token after it (the
                 * C2 review input found the decision testing the
                 * '(' itself, which made every cast a group and
                 * the callback unreachable).
                 */
                sc_expr_advance(e);
                if (starts_type(e)) {
                    /* A cast: the type name callback consumes
                     * through the matching ')'. */
                    if (e->typename_fn == NULL) {
                        sc_expr_diag_unsupported(
                            e, tok, "cast expression", "M6");
                        e->latched_error = true;
                        break;
                    }
                    if (e->typename_fn(e->typename_ctx, &e->cur,
                                       &type_id)
                        != SC_OK) {
                        e->latched_error = true;
                        break;
                    }
                    /* The callback consumed the type name and the
                     * ')' directly from the preprocessor: this
                     * lookahead is stale and must be refetched
                     * (found by the sizeof driver probe). */
                    e->have_cur = false;
                    op.token_kind = SC_XOP_CAST;
                    op.precedence = PR_UNARY;
                    op.flags = SC_OPF_PREFIX;
                    op.suppress_save = 0u;
                    op.file_id = tok->file_id;
                    op.offset = tok->offset;
                    op.aux_a = type_id;
                    op.aux_b = 0u;
                    if (sc_expr_push_op(e, &op) != SC_OK) {
                        return SC_OUT_OF_MEMORY;
                    }
                    expect_operand = true;
                    break;
                }
                op.token_kind = SC_XOP_GROUP;
                op.precedence = 0u;
                op.flags = SC_OPF_NONE;
                op.suppress_save = 0u;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                /* The '(' was already consumed above: no second
                 * advance (the double pull skipped the first
                 * token of every plain group, found by the
                 * group test). */
                expect_operand = true;
                break;
            }
            case SC_TOKEN_KW_SIZEOF:
            case SC_TOKEN_KW__ALIGNOF:
            case SC_TOKEN_KW_ALIGNOF: {
                bool is_sizeof = kind == SC_TOKEN_KW_SIZEOF;
                ScExprOp op;

                sc_expr_advance(e);
                {
                    const SC_Token *next = sc_expr_peek(e);

                    if (next->kind == SC_TOKEN_LPAREN) {
                        /* Look one past the paren: a type start
                         * selects the type form (C23 resolves
                         * the sizeof ambiguity exactly this way;
                         * alignof takes the type form only). */
                        sc_expr_advance(e);
                        if (starts_type(e) || !is_sizeof) {
                            uint32_t type_id = 0u;

                            if (e->typename_fn == NULL) {
                                sc_expr_diag_unsupported(
                                    e, tok,
                                    is_sizeof
                                        ? "sizeof of a type name"
                                        : "alignof of a type name",
                                    "M6");
                                e->latched_error = true;
                                break;
                            }
                            if (e->typename_fn(e->typename_ctx,
                                               &e->cur, &type_id)
                                != SC_OK) {
                                e->latched_error = true;
                                break;
                            }
                            /* The callback consumed through ')':
                             * refetch the lookahead. */
                            e->have_cur = false;
                            {
                                const SC_Type *rec = sc_type_get(
                                    e->types, type_id);
                                uint64_t value;

                                if (rec == NULL) {
                                    e->latched_error = true;
                                    break;
                                }
                                if (is_sizeof) {
                                    if (!sc_type_is_complete(
                                            e->types, type_id)) {
                                        sc_expr_diag_error(
                                            e, tok,
                                            "sizeof of an "
                                            "incomplete type");
                                        e->latched_error = true;
                                        break;
                                    }
                                    value = rec->size;
                                } else {
                                    /* Probe: gcc rejects
                                     * _Alignof of an incomplete
                                     * tag ("invalid application of
                                     * '_Alignof' to incomplete
                                     * type 'struct s'"). */
                                    if (!sc_type_is_complete(
                                            e->types, type_id)) {
                                        sc_expr_diag_error(
                                            e, tok,
                                            "alignof of an "
                                            "incomplete type");
                                        e->latched_error = true;
                                        break;
                                    }
                                    value = rec->alignment;
                                }
                                {
                                    SC_Value v = val_zero(
                                        e, SC_TYPE_ID_ULONG);

                                    v.u.scalar = value;
                                    if (sc_expr_push_val(e, &v)
                                        != SC_OK) {
                                        return SC_OUT_OF_MEMORY;
                                    }
                                }
                            }
                            expect_operand = false;
                            break;
                        }
                        /* sizeof (expression): the paren is a
                         * group; the operand parses unevaluated
                         * through the group rule. */
                        {
                            ScExprOp group;

                            group.token_kind = SC_XOP_GROUP;
                            group.precedence = 0u;
                            group.flags = SC_OPF_NONE;
                            group.suppress_save = 0u;
                            group.file_id = tok->file_id;
                            group.offset = tok->offset;
                            group.aux_a = 0u;
                            group.aux_b = 0u;
                            if (sc_expr_push_op(e, &group)
                                != SC_OK) {
                                return SC_OUT_OF_MEMORY;
                            }
                        }
                        op.token_kind = SC_XOP_SIZEOF_T;
                        op.precedence = PR_UNARY;
                        op.flags = SC_OPF_PREFIX | SC_OPF_GROUP_HELD;
                        op.suppress_save = e->suppress_mode;
                        op.file_id = tok->file_id;
                        op.offset = tok->offset;
                        op.aux_a = SC_TYPE_ID_NONE;
                        op.aux_b = 0u;
                        if (sc_expr_push_op(e, &op) != SC_OK) {
                            return SC_OUT_OF_MEMORY;
                        }
                        /* Open the unevaluated operand window:
                         * the reduce restores suppress_save (the
                         * nesting rule, expression_internal.h). */
                        e->suppress_mode = 1u;
                        expect_operand = true;
                        break;
                    }
                    if (!is_sizeof) {
                        sc_expr_diag_error(
                            e, next, "expected '(' after alignof");
                        e->latched_error = true;
                        break;
                    }
                    /* The unparenthesized sizeof expression form:
                     * the operand parses as an unevaluated unary
                     * expression. */
                    op.token_kind = SC_XOP_SIZEOF_T;
                    op.precedence = PR_UNARY;
                    op.flags = SC_OPF_PREFIX;
                    op.suppress_save = e->suppress_mode;
                    op.file_id = tok->file_id;
                    op.offset = tok->offset;
                    op.aux_a = SC_TYPE_ID_NONE;
                    op.aux_b = 0u;
                    if (sc_expr_push_op(e, &op) != SC_OK) {
                        return SC_OUT_OF_MEMORY;
                    }
                    e->suppress_mode = 1u;
                    expect_operand = true;
                }
                break;
            }
            case SC_TOKEN_MINUS:
            case SC_TOKEN_TILDE:
            case SC_TOKEN_BANG:
            case SC_TOKEN_PLUS:
            case SC_TOKEN_PLUSPLUS:
            case SC_TOKEN_MINUSMINUS:
            case SC_TOKEN_AMP:
            case SC_TOKEN_STAR: {
                ScExprOp op;

                if (kind == SC_TOKEN_AMP ||
                    kind == SC_TOKEN_STAR) {
                    sc_expr_diag_unsupported(
                        e, tok,
                        kind == SC_TOKEN_AMP
                            ? "address of expression"
                            : "pointer dereference",
                        "M7");
                    e->latched_error = true;
                    break;
                }
                if ((kind == SC_TOKEN_PLUSPLUS ||
                     kind == SC_TOKEN_MINUSMINUS)
                    && entry == ENTRY_CONSTANT) {
                    sc_expr_diag_error(
                        e, tok,
                        "increment and decrement are not allowed "
                        "in a constant expression");
                    e->latched_error = true;
                    break;
                }
                op.token_kind = kind;
                op.precedence = PR_UNARY;
                op.flags = SC_OPF_PREFIX | SC_OPF_RASSOC;
                op.suppress_save = 0u;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = true;
                break;
            }
            default:
                sc_expr_diag_error(e, tok,
                                   "expected an expression");
                e->latched_error = true;
                break;
            }
            continue;
        }

        /* Operator position. */
        if (kind == SC_TOKEN_LPAREN ||
            kind == SC_TOKEN_LBRACKET ||
            kind == SC_TOKEN_PERIOD || kind == SC_TOKEN_ARROW) {
            /* Postfix forms. */
            if (kind == SC_TOKEN_LPAREN) {
                sc_expr_diag_unsupported(e, tok,
                                         "function call", "M6");
                e->latched_error = true;
                break;
            }
            if (kind == SC_TOKEN_LBRACKET) {
                sc_expr_diag_unsupported(e, tok,
                                         "subscript expression",
                                         "M7");
                e->latched_error = true;
                break;
            }
            sc_expr_diag_unsupported(
                e, tok, "member access",
                kind == SC_TOKEN_ARROW ? "M7" : "M8");
            e->latched_error = true;
            break;
        }
        if (kind == SC_TOKEN_PLUSPLUS ||
            kind == SC_TOKEN_MINUSMINUS) {
            /* Postfix increment or decrement over the top value.
             * reduce_incdec peeks the lvalue and owns the stack
             * slot until the store completes (the postfix result
             * is the OLD value; the live protocol). */
            SC_Value result;

            if (entry == ENTRY_CONSTANT) {
                sc_expr_diag_error(
                    e, tok,
                    "increment and decrement are not allowed in "
                    "a constant expression");
                e->latched_error = true;
                break;
            }
            if (reduce_incdec(e, kind, false, &result) != SC_OK) {
                if (!e->latched_error) {
                    e->latched_error = true;
                }
                break;
            }
            if (sc_expr_push_val(e, &result) != SC_OK) {
                return SC_OUT_OF_MEMORY;
            }
            sc_expr_advance(e);
            continue;
        }
        if (kind == SC_TOKEN_RPAREN) {
            /*
             * Close the innermost group paren: reduce everything
             * above the group marker first, then pop it. A ')'
             * with no group anywhere in the stack is the caller's
             * terminator. A cast consumed its own ')' through the
             * type name callback.
             */
            size_t gi;
            bool has_group = false;

            for (gi = e->ops_count; gi > 0u; --gi) {
                if (e->ops[gi - 1u].token_kind == SC_XOP_GROUP) {
                    has_group = true;
                    break;
                }
            }
            if (has_group) {
                if (reduce_above(e, SC_XOP_GROUP) != SC_OK) {
                    return SC_ERROR;
                }
                if (e->latched_error) {
                    break;
                }
                --e->ops_count; /* pop the group */
                sc_expr_advance(e);
                expect_operand = false;
                continue;
            }
            break; /* not ours: the caller's terminator */
        }
        if (kind == SC_TOKEN_QUESTION) {
            /* The conditional operator: reduce the condition
             * (everything binding tighter than the conditional
             * level; the operator is right associative), decide
             * or emit the branch, push the marker. */
            if (reduce_by_prec(e, PR_COND, false) != SC_OK
                || e->latched_error) {
                if (e->latched_error) {
                    break;
                }
                return SC_ERROR;
            }
            {
                SC_Value cond;
                ScExprOp op;

                if (e->vals_count == 0u) {
                    e->latched_error = true;
                    break;
                }
                cond = e->vals[e->vals_count - 1u];
                if (!sc_expr_type_integer(e, cond.type_id)) {
                    /* C23 6.5.15: the controlling expression of
                     * the conditional operator must have scalar
                     * type; the M5 scalar surface is the integer
                     * kinds (pointers arrive with M7). Probe: gcc
                     * rejects `(void)0 ? 1 : 2` ("void value not
                     * ignored as it ought to be"). */
                    sc_expr_diag_error(
                        e, tok,
                        "the controlling expression must have "
                        "a scalar type");
                    e->latched_error = true;
                    break;
                }
                if (cond.kind == SC_LOC_MEMORY
                    && e->suppress_mode != 0u) {
                    /* Inside an unevaluated or dead window no
                     * branch may be emitted: the suppressed load
                     * turns the raw lvalue into the placeholder
                     * immediate and the DECIDED path runs (the
                     * whole window is type only). */
                    SC_Value loaded;

                    if (load_lvalue(e, &cond, &loaded) != SC_OK) {
                        e->latched_error = true;
                        break;
                    }
                    e->vals[e->vals_count - 1u] = loaded;
                    cond = loaded;
                }
                if (entry == ENTRY_CONSTANT
                    && cond.kind != SC_LOC_IMMEDIATE) {
                    sc_expr_diag_error(
                        e, tok,
                        "expression is not an integer constant "
                        "expression");
                    e->latched_error = true;
                    break;
                }
                op.token_kind = SC_XOP_COND;
                op.precedence = PR_COND;
                op.flags = SC_OPF_NONE;
                op.suppress_save = e->suppress_mode;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (cond.kind == SC_LOC_IMMEDIATE) {
                    bool cond_true = cond.u.scalar != 0u;

                    op.flags |= SC_OPF_DECIDED;
                    /* A decided condition: the untaken arm parses
                     * under dead branch suppression (a window the
                     * COND_MID reduce closes through
                     * op.suppress_save); the taken arm evaluates
                     * normally. */
                    if (!cond_true) {
                        op.flags |= SC_OPF_DEAD_TRUE;
                        if (e->constant_context
                            || e->selector != NULL) {
                            e->suppress_mode = 2u;
                        }
                    } else {
                        op.flags |= SC_OPF_DEAD_FALSE;
                    }
                } else {
                    uint32_t label_false =
                        sc_spool_new_label(e->spool);
                    uint32_t label_end =
                        sc_spool_new_label(e->spool);

                    op.flags |= SC_OPF_COND_REG;
                    op.aux_a = label_false;
                    op.aux_b = label_end;
                    /* Consume the condition value. */
                    --e->vals_count;
                    if (emit_zero_branch(
                            e, SC_SEMOP_CMP_EQ, cond.type_id,
                            sc_expr_type_width(
                                e, sc_expr_promoted_type(
                                       e, cond.type_id)),
                            &cond, label_false) != SC_OK) {
                        break;
                    }
                }
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
            }
            sc_expr_advance(e);
            expect_operand = true;
            continue;
        }
        if (kind == SC_TOKEN_COLON) {
            /* The conditional's arm separator: reduce the true
             * arm above the COND entry, then push COND_MID. */
            if (reduce_to_cond(e) != SC_OK || e->latched_error) {
                if (e->latched_error) {
                    break;
                }
                return SC_ERROR;
            }
            {
                ScExprOp *cond_entry = NULL;
                size_t i;
                ScExprOp op;

                for (i = e->ops_count; i > 0u; --i) {
                    if (e->ops[i - 1u].token_kind
                        == SC_XOP_COND) {
                        cond_entry = &e->ops[i - 1u];
                        break;
                    }
                }
                if (cond_entry == NULL) {
                    sc_expr_diag_error(
                        e, tok,
                        "':' without a matching '?'");
                    e->latched_error = true;
                    break;
                }
                if ((cond_entry->flags & SC_OPF_COND_REG)
                    != 0u) {
                    /*
                     * Hold the true arm in its merge location
                     * FIRST (the documented lowering): a bare
                     * lvalue arm loads and an immediate arm
                     * materializes into a fresh register, both
                     * BEFORE the jump over the false arm, so the
                     * held register exists on the taken path and
                     * the false arm's merge targets it (holding
                     * at the reduce instead placed the load after
                     * the false label, on the wrong path).
                     */
                    SC_Value *true_slot;
                    uint8_t arm_width;

                    if (e->vals_count == 0u) {
                        e->latched_error = true;
                        break;
                    }
                    true_slot = &e->vals[e->vals_count - 1u];
                    arm_width = sc_expr_type_width(
                        e, true_slot->type_id);
                    if (true_slot->kind == SC_LOC_MEMORY) {
                        SC_Value loaded;

                        if (load_lvalue(e, true_slot,
                                        &loaded) != SC_OK) {
                            e->latched_error = true;
                            break;
                        }
                        e->vals[e->vals_count - 1u] = loaded;
                    } else if (true_slot->kind
                               == SC_LOC_IMMEDIATE) {
                        SC_Value held;
                        SC_Status hold_status;

                        hold_status = sc_selector_emit(
                            e->selector, SC_SEMOP_MOVE,
                            true_slot->type_id, arm_width,
                            true_slot, NULL, 0u, e->vals,
                            e->vals_count, NULL, &held);
                        if (hold_status != SC_OK) {
                            e->latched_error = true;
                            break;
                        }
                        e->stat_emitted = e->stat_emitted + 1u;
                        e->vals[e->vals_count - 1u] = held;
                    }
                    /* Jump over the false arm and open it. */
                    if (sc_selector_emit_jump(
                            e->selector,
                            cond_entry->aux_b) != SC_OK) {
                        e->latched_error = true;
                        break;
                    }
                    e->stat_emitted = e->stat_emitted + 1u;
                    if (sc_spool_label_here(
                            e->spool, cond_entry->aux_a)
                        != SC_OK) {
                        e->latched_error = true;
                        break;
                    }
                } else {
                    /* A decided condition: move the suppression
                     * window to the false arm. The transition
                     * stays INSIDE the conditional's window: the
                     * taken (false) arm parses under the mode
                     * the conditional was ENTERED in (the entry's
                     * saved window: 0 at top level, 1 inside a
                     * sizeof operand, 2 inside a dead branch);
                     * the dead arm parses under dead branch
                     * suppression. The COND_MID reduce closes
                     * the window (the nesting rule,
                     * expression_internal.h). */
                    if ((cond_entry->flags & SC_OPF_DEAD_TRUE)
                        != 0u) {
                        e->suppress_mode =
                            cond_entry->suppress_save;
                    } else if ((cond_entry->flags
                                & SC_OPF_DEAD_FALSE) != 0u) {
                        e->suppress_mode = 2u;
                    }
                }
                op.token_kind = SC_XOP_COND_MID;
                op.precedence = PR_COND;
                op.flags = SC_OPF_NONE;
                op.suppress_save = 0u;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
            }
            sc_expr_advance(e);
            expect_operand = true;
            continue;
        }

        {
            uint8_t prec = binop_prec(kind);

            if (prec == 0u) {
                /* Not an operator we own: end of the expression
                 * (a terminator like ';' or '}'). */
                break;
            }
            if (prec == PR_COMMA && entry != ENTRY_EXPRESSION) {
                /* A depth zero comma ends the expression in the
                 * constant and assignment entries (C23 grammar:
                 * the constant expression and the assignment
                 * expression stop before the comma operator; the
                 * static_assert message form and the initializer
                 * lists rely on this). The comma is the caller's
                 * token: it stays in the leftover lookahead. */
                break;
            }
            if (entry == ENTRY_CONSTANT
                && (tok_is_assign(kind))) {
                sc_expr_diag_error(
                    e, tok,
                    "assignment is not allowed in a constant "
                    "expression");
                e->latched_error = true;
                break;
            }

            /* Reduce operators binding at least as tight (left
             * associative) or strictly tighter (right
             * associative: assignment). */
            if (reduce_by_prec(e, prec,
                               prec != PR_ASSIGN) != SC_OK
                || e->latched_error) {
                if (e->latched_error) {
                    break;
                }
                return SC_ERROR;
            }

            /* The short circuit operators decide at push time. */
            if (kind == SC_TOKEN_ANDAND ||
                kind == SC_TOKEN_OROR) {
                SC_Value left;
                ScExprOp op;

                if (e->vals_count == 0u) {
                    e->latched_error = true;
                    break;
                }
                left = e->vals[e->vals_count - 1u];
                if (left.kind == SC_LOC_MEMORY
                    && e->suppress_mode != 0u) {
                    /* Inside an unevaluated or dead window no
                     * branch may be emitted: the suppressed load
                     * turns the raw lvalue into the placeholder
                     * immediate and the decided path runs (the
                     * whole window is type only). */
                    SC_Value loaded;

                    if (load_lvalue(e, &left, &loaded) != SC_OK) {
                        e->latched_error = true;
                        break;
                    }
                    e->vals[e->vals_count - 1u] = loaded;
                    left = loaded;
                }
                op.token_kind = kind;
                op.precedence = prec;
                op.flags = SC_OPF_NONE;
                op.suppress_save = e->suppress_mode;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (left.kind == SC_LOC_IMMEDIATE) {
                    bool left_true = left.u.scalar != 0u;
                    bool is_and = kind == SC_TOKEN_ANDAND;
                    /* Decided: (&& with a zero left) or (|| with a
                     * nonzero left) has a dead right operand. */
                    bool dead_right =
                        is_and ? !left_true : left_true;

                    op.flags |= SC_OPF_DECIDED;
                    if (dead_right) {
                        /* The result is the decided constant: 0
                         * for a failed &&, 1 for a passed ||.
                         * Open the dead branch window here; the
                         * reduce restores op.suppress_save (the
                         * nesting rule, expression_internal.h). */
                        op.aux_a = is_and ? 0u : 1u;
                        op.flags |= SC_OPF_DEAD_TRUE;
                        if (e->constant_context
                            || e->selector != NULL) {
                            e->suppress_mode = 2u;
                        }
                    }
                    /* A live right operand yields (right != 0) at
                     * reduce time. The left value stays for the
                     * reduce. */
                } else if (entry == ENTRY_CONSTANT) {
                    sc_expr_diag_error(
                        e, tok,
                        "expression is not an integer constant "
                        "expression");
                    e->latched_error = true;
                    break;
                } else {
                    uint32_t target =
                        sc_spool_new_label(e->spool);
                    uint32_t end_label =
                        sc_spool_new_label(e->spool);
                    bool is_and = kind == SC_TOKEN_ANDAND;

                    op.flags |= SC_OPF_COND_REG;
                    op.aux_a = target;
                    op.aux_b = end_label;
                    --e->vals_count; /* consumed by the branch */
                    if (emit_zero_branch(
                            e,
                            is_and ? SC_SEMOP_CMP_EQ
                                   : SC_SEMOP_CMP_NE,
                            left.type_id,
                            sc_expr_type_width(
                                e, sc_expr_promoted_type(
                                       e, left.type_id)),
                            &left, target) != SC_OK) {
                        break;
                    }
                }
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = true;
                continue;
            }

            {
                ScExprOp op;

                op.token_kind = kind;
                op.precedence = prec;
                op.flags = prec == PR_ASSIGN ? SC_OPF_RASSOC
                                             : SC_OPF_NONE;
                op.suppress_save = 0u;
                op.file_id = tok->file_id;
                op.offset = tok->offset;
                op.aux_a = 0u;
                op.aux_b = 0u;
                if (sc_expr_push_op(e, &op) != SC_OK) {
                    return SC_OUT_OF_MEMORY;
                }
                sc_expr_advance(e);
                expect_operand = true;
                continue;
            }
        }
    }

    /* Final reduction: everything above the start sentinel. */
    if (!e->latched_error) {
        if (reduce_above(e, SC_XOP_START) != SC_OK) {
            return SC_ERROR;
        }
    }
    if (e->latched_error) {
        sc_expr_skip_to_end(e);
        /* An error can abandon an open suppression window (a
         * sizeof operand or a dead arm that never reduced);
         * begin_expression would also clear it, but the parse
         * entry contract leaves a clean engine either way. */
        e->suppress_mode = 0u;
        return SC_ERROR;
    }
    if (e->vals_count != 1u) {
        /* An unbalanced expression (a dangling operator). */
        sc_expr_diag_error(e, NULL, "malformed expression");
        sc_expr_skip_to_end(e);
        e->suppress_mode = 0u;
        return SC_ERROR;
    }
    *out = e->vals[0u];
    if (e->suppress_mode != 0u) {
        e->suppress_mode = 0u;
    }
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Public parse entries                                              */
/* ---------------------------------------------------------------- */

/*
 * Resets the per expression state inside a scratch mark pair:
 * stacks, latched flags, suppression, and the counters' depth
 * tracking. The caller rewinds the mark after the expression.
 */
static SC_Status begin_expression(SC_ExprEngine *e)
{
    /*
     * The stacks are rebuilt per expression: they live inside the
     * per expression scratch mark, and the rewind at the end of
     * every expression releases their storage. Keeping the old
     * pointers would leave them dangling into arena space the
     * next allocation reuses (the parser test process found the
     * corruption; a single shot driver did not).
     */
    e->ops = NULL;
    e->ops_count = 0u;
    e->ops_cap = 0u;
    e->vals = NULL;
    e->vals_count = 0u;
    e->vals_cap = 0u;
    e->latched_error = false;
    e->suppress_mode = 0u;
    /* The caller's seeded tokens SURVIVE the entry: they are the
     * handoff contract (sc_expr_seed) and are consumed by the
     * parse's first pulls; clearing them here would lose the
     * parser's pre-pulled tokens (found by the driver probes). */
    e->have_cur = false;
    e->stat_expressions = e->stat_expressions + 1u;
    return SC_OK;
}

SC_ConstResult sc_expr_parse_constant(SC_ExprEngine *e)
{
    SC_ConstResult out;
    SC_Value value;
    SC_ArenaMark mark;
    SC_Status status;

    out.status = SC_ERROR;
    out.is_constant = false;
    out.is_unsigned = false;
    out.bits = 0u;
    out.type_id = SC_TYPE_ID_NONE;
    if (e == NULL) {
        out.status = SC_INVALID_ARGUMENT;
        return out;
    }
    e->constant_context = true;
    mark = sc_arena_mark(e->scratch);
    (void)begin_expression(e);
    status = parse_once(e, ENTRY_CONSTANT, &value);
    (void)sc_arena_rewind(e->scratch, mark);
    e->constant_context = false;
    if (status != SC_OK) {
        out.status = status == SC_OUT_OF_MEMORY
                         ? SC_OUT_OF_MEMORY
                         : SC_ERROR;
        return out;
    }
    if (value.kind != SC_LOC_IMMEDIATE) {
        sc_expr_diag_error(NULL == NULL ? e : e, NULL,
                           "expression is not an integer constant "
                           "expression");
        out.status = SC_ERROR;
        return out;
    }
    out.status = SC_OK;
    out.is_constant = true;
    out.is_unsigned =
        (value.flags & SC_VALUE_UNSIGNED) != 0u;
    out.bits = value.u.scalar;
    out.type_id = value.type_id;
    return out;
}

SC_Status sc_expr_parse_assignment(SC_ExprEngine *e,
                                   SC_Value *out_value)
{
    SC_ArenaMark mark;
    SC_Status status;

    if (e == NULL || out_value == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (e->selector == NULL || e->spool == NULL) {
        /* The constant only configuration parses constants and
         * diagnoses everything that would emit. */
        SC_ConstResult r = sc_expr_parse_constant(e);

        if (r.status == SC_OK) {
            out_value->type_id = r.type_id;
            out_value->kind = SC_LOC_IMMEDIATE;
            out_value->flags =
                r.is_unsigned ? SC_VALUE_UNSIGNED : 0u;
            out_value->reserved = 0u;
            out_value->location = -1;
            out_value->escape_value_node = SC_ESCAPE_NODE_NONE;
            out_value->object_node = SC_ESCAPE_NODE_NONE;
            out_value->u.scalar = r.bits;
            return SC_OK;
        }
        return r.status;
    }
    mark = sc_arena_mark(e->scratch);
    (void)begin_expression(e);
    status = parse_once(e, ENTRY_ASSIGNMENT, out_value);
    (void)sc_arena_rewind(e->scratch, mark);
    return status;
}

SC_Status sc_expr_parse_expression(SC_ExprEngine *e,
                                   SC_Value *out_value)
{
    SC_ArenaMark mark;
    SC_Status status;

    if (e == NULL || out_value == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (e->selector == NULL || e->spool == NULL) {
        SC_ConstResult r = sc_expr_parse_constant(e);

        if (r.status == SC_OK) {
            out_value->type_id = r.type_id;
            out_value->kind = SC_LOC_IMMEDIATE;
            out_value->flags =
                r.is_unsigned ? SC_VALUE_UNSIGNED : 0u;
            out_value->reserved = 0u;
            out_value->location = -1;
            out_value->escape_value_node = SC_ESCAPE_NODE_NONE;
            out_value->object_node = SC_ESCAPE_NODE_NONE;
            out_value->u.scalar = r.bits;
            return SC_OK;
        }
        return r.status;
    }
    mark = sc_arena_mark(e->scratch);
    (void)begin_expression(e);
    status = parse_once(e, ENTRY_EXPRESSION, out_value);
    (void)sc_arena_rewind(e->scratch, mark);
    return status;
}
