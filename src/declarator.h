#ifndef SPACEYC_DECLARATOR_H
#define SPACEYC_DECLARATOR_H

#include "scstd/base.h"
#include "type.h"

/*
 * Declarator operation engine (design sections 2.3 "Declarators",
 * 3.2, 3.6).
 *
 * Declarators are not persistent syntax trees. The parser scans the
 * token stream and pushes one SC_DeclOp per declarator constructor
 * onto this scratch arena op stack; when the declarator (or one
 * nested parameter declarator) is complete, the applier constructs
 * the derived type and the parser rewinds the consumed range.
 *
 * Reentrancy without host recursion (design 3.6): a function
 * declarator's parameter list contains further declarators. The
 * parser pushes the nested parameter's ops ABOVE a watermark of the
 * outer sequence, applies the sub range [mark, count), records the
 * resulting parameter type id, rewinds to the watermark, and only
 * then pushes the FUNCTION op carrying the parameter type ids.
 * Every range is therefore independently well formed: paren ops
 * inside a range are balanced within that range, and the applier
 * never sees outer state.
 *
 * Module boundary (design 3.2): this module owns temporary
 * declarator operations and the derived type construction. It emits
 * no diagnostics; every rejected form returns a status from the
 * taxonomy below and the parser diagnoses. Storage: static singleton
 * state in declarator.c, arena owned, create and destroy only
 * (codebase pattern documented in src/interner.c).
 *
 * Lifetime: one op stack per translation unit; ids returned by the
 * applier live in the type table, not here.
 */

/* Constructor kinds. LPAREN and RPAREN are grouping markers. */
typedef enum {
    SC_DECL_OP_POINTER = 0, /* prefix `*` plus its qualifier list */
    SC_DECL_OP_ARRAY,       /* suffix `[n]`; aux is the element count
                               or SC_TYPE_ARRAY_INCOMPLETE */
    SC_DECL_OP_FUNCTION,    /* suffix `(parameter list)`; param_ids
                               borrowed from parser scratch, valid
                               until the applier returns */
    SC_DECL_OP_LPAREN,      /* grouping marker */
    SC_DECL_OP_RPAREN,      /* grouping marker */
    SC_DECL_OP_IDENT        /* the declared identifier; aux is the
                               interned name id. Absent in abstract
                               declarators such as unnamed
                               parameters `int f(int *)`. */
} SC_DeclOpKind;

/*
 * One pushed constructor. Layout is compact by ACS 18.1; the two
 * pointer fields below are the only non inline payload and exist
 * solely for FUNCTION ops (borrowed view, see above).
 */
typedef struct {
    const uint32_t *param_ids; /* FUNCTION: parameter type ids */
    size_t param_count;        /* FUNCTION: parameter count */
    uint32_t aux_id;           /* POINTER: 0; ARRAY: element count or
                                  SC_TYPE_ARRAY_INCOMPLETE; IDENT:
                                  interned name id; FUNCTION: 0 */
    uint16_t kind;             /* SC_DeclOpKind */
    uint16_t qualifiers;       /* POINTER/ARRAY: SC_TYPE_QUAL_* bits */
} SC_DeclOp;

/*
 * Applier failure taxonomy. Every value the parser can turn into a
 * C23 constraint or syntax diagnostic is distinct; contract
 * violations (unbalanced range, empty range, bad kind bits) are
 * SC_DECL_E_SYNTAX and indicate a caller bug the tests must catch.
 */
typedef enum {
    SC_DECL_OK = 0,
    SC_DECL_E_SYNTAX,           /* unbalanced parens, empty range,
                                   unknown op kind, missing IDENT in a
                                   named context */
    SC_DECL_E_RETURN_ARRAY,     /* function returning array (C23 6.7.7) */
    SC_DECL_E_RETURN_FUNCTION,  /* function returning function */
    SC_DECL_E_ARRAY_OF_FUNCTION,/* array of functions */
    SC_DECL_E_ARRAY_ELEMENT,    /* sized array of incomplete elements */
    SC_DECL_E_QUAL_RESTRICT,    /* restrict on a non pointer */
    SC_DECL_E_QUAL_FUNC,        /* qualifier combination C23 forbids on
                                   a function type */
    SC_DECL_E_RESOURCE          /* arena growth failure or type table
                                   rejection (SC_OK input; parser
                                   classifies as resource) */
} SC_DeclStatus;

typedef struct SC_DeclStack SC_DeclStack;

/*
 * Returns the live op stack singleton, or NULL when none exists.
 *
 * Contract extension recorded for milestone M4: the parser borrows
 * the singleton across one translation unit the same way it borrows
 * the interner from the preprocessor; create-while-live is rejected
 * (caller error), so a borrower needs a non-creating accessor.
 */
SC_DeclStack *sc_decl_stack_singleton(void);

/*
 * Creates the singleton op stack. Returns NULL only when the
 * internal arena cannot be initialized. A second create while the
 * singleton exists is rejected with NULL (caller error, tested).
 */
SC_DeclStack *sc_decl_stack_create(void);

/*
 * Releases the live stack; a NULL argument is a no operation. The
 * handle follows the codebase singleton pattern: one stack may be
 * live at a time, so the call releases the live stack.
 */
void sc_decl_stack_destroy(SC_DeclStack *stack);

/* Empties the stack, retaining arena capacity for reuse. */
SC_Status sc_decl_stack_reset(SC_DeclStack *stack);

/* Current op count; also the watermark for nested ranges. */
size_t sc_decl_stack_count(const SC_DeclStack *stack);

/*
 * Pushes one op. Copy semantics: the op value is copied; the
 * param_ids view of a FUNCTION op is borrowed from the caller and
 * must stay valid until the matching apply. Growth is checked and
 * preserves the live sequence on failure; the capacity doubling
 * reports SC_OVERFLOW, and a capacity that can no longer double
 * reports SC_LIMIT_EXCEEDED.
 */
SC_Status sc_decl_stack_push(SC_DeclStack *stack, const SC_DeclOp *op);

/*
 * Op at index i. An out of range index is a caller bug reported as
 * a fatal diagnostic with a NULL return (the codebase has no abort
 * mechanism on these paths; the defensive behavior is the documented
 * contract, matching src/declarator.c).
 */
const SC_DeclOp *sc_decl_stack_get(const SC_DeclStack *stack, size_t i);

/*
 * Rewinds the live op sequence to mark, dropping every op pushed
 * above it. The mark must be a previously returned count (a
 * watermark); mark above the current count is rejected with
 * SC_INVALID_ARGUMENT, as is a NULL stack. Arena capacity is
 * retained and the ops below mark are untouched.
 *
 * Contract extension recorded for milestone M4: the header's
 * watermark protocol (banner) names the rewind as the parser's step
 * after applying a nested range, but the frozen surface had no call
 * for it. This call is that step; it changes no other behavior.
 */
SC_Status sc_decl_stack_rewind(SC_DeclStack *stack, size_t mark);

/*
 * Constructs the derived type described by ops[lo, hi).
 *
 * Algorithm (iterative, no host recursion, linear in op count; ACS
 * 24.1, design 3.6): each op is assigned its paren depth within the
 * range; constructors are applied to base_type_id from the OUTERMOST
 * binding layer inward: for depth 0 up to the maximum depth, apply
 * the level's POINTER ops in token order, then its ARRAY and
 * FUNCTION ops in reverse token order. This is the exact reverse of
 * C binding order and reproduces the standard's declarator
 * semantics; every supported form is exercised by tests/parser.
 *
 * On success out_type_id receives the constructed type id and
 * out_name_id receives the IDENT op's interned name, or 0 when the
 * range is an abstract declarator. out_name_id may be NULL. NULL
 * out_type_id is a contract violation reported as a fatal diagnostic
 * with SC_DECL_E_SYNTAX (no abort mechanism exists; matching the
 * implementation). A range containing more than one IDENT op is
 * SC_DECL_E_SYNTAX.
 *
 * Constraint checks run during application: a function whose return
 * type would be an array or function, an array of functions, a
 * sized array of incomplete elements, restrict on a non pointer, and
 * the C23 function type qualifier rules each fail with the matching
 * SC_DECL_E_* status and construct nothing. Qualifiers on ARRAY ops
 * qualify the element type per C23 6.7.3. The base type id must
 * already exist in the table.
 */
SC_DeclStatus sc_declarator_apply(SC_DeclStack *stack, size_t lo,
                                  size_t hi, uint32_t base_type_id,
                                  uint32_t *out_type_id,
                                  uint32_t *out_name_id);

#endif
