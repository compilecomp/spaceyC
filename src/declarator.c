/*
 * Declarator operation engine (design sections 2.3 "Declarators",
 * 3.2, 3.6; C standard sections 17, 20, 24).
 *
 * REPRESENTATION:
 *   - One arena owned by this module holds the growable SC_DeclOp
 *     array AND the applier's per-call scratch. The op array is a
 *     doubling arena array: growth copies the live sequence into the
 *     doubled array and leaves the superseded array dead in the arena
 *     until destroy (the documented scstd/hash.c decision; the series
 *     is bounded by the doubling schedule). Ops never move while
 *     below the watermark being built, so parser watermarks are
 *     indices and stay valid across growth.
 *   - The applier's scratch (paren depths, per level slot offsets,
 *     and the pointer/suffix op index buckets) is allocated from the
 *     same arena between a mark and a rewind around every apply call.
 *     The op array is always allocated before the mark, so the
 *     rewind releases exactly the scratch and nothing the stack
 *     still owns. No per-call storage survives the call.
 *
 * APPLY ALGORITHM (the declarator.h contract; linear in op count):
 *   - Pass one assigns each op its paren depth inside the range with
 *     a plain counter (LPAREN opens a level, RPAREN closes one; an
 *     unbalanced range is SC_DECL_E_SYNTAX). Markers carry depths
 *     too but are never applied.
 *   - Pass two counts, per depth level, the POINTER ops and the
 *     ARRAY/FUNCTION ops; prefix sums give each level a slot range
 *     in two index buckets. Filling the pointer bucket ascending
 *     over the range and the suffix bucket descending over the range
 *     yields, for every level, pointer ops in token order and
 *     array/function ops in reverse token order without any nested
 *     scan. A pass one and a half (linear) rejects empty paren
 *     groups first, so the whole pre-application work is three
 *     linear passes over the range.
 *   - Application walks levels from 0 (the outermost binding layer)
 *     inward, folding each op into the running type id: the level's
 *     POINTER ops first, then the level's ARRAY/FUNCTION ops. This
 *     is the exact reverse of C23 declarator binding order and
 *     reproduces the standard's semantics for every supported form
 *     (verified case by case by the scratch driver in
 *     scripts/scratch-a1).
 *
 * CONSTRAINT CHECKS (checked during application, construct nothing:
 * the out parameters are written only on success; intermediate
 * derived types that were already interned stay in the table, they
 * are canonical records, not parser state):
 *   - SC_DECL_E_RETURN_ARRAY / SC_DECL_E_RETURN_FUNCTION: a FUNCTION
 *     op whose return type would be an array or function (C23 6.7.7).
 *   - SC_DECL_E_ARRAY_OF_FUNCTION: an ARRAY op over a function type.
 *   - SC_DECL_E_ARRAY_ELEMENT: an ARRAY op whose element type is
 *     incomplete (C23 requires a complete element type; only the
 *     outermost count may be omitted, so both a sized array of
 *     incomplete elements and `int a[][]` land here).
 *   - SC_DECL_E_QUAL_FUNC: restrict on a pointer to function
 *     (C23 6.7.4: restrict qualifies pointers to object or
 *     incomplete types only; confirmed against GCC 14.2).
 *   - SC_DECL_E_QUAL_RESTRICT: restrict arriving on a non pointer
 *     through the ARRAY op element qualification below.
 *   - Qualifiers on an ARRAY op qualify the ELEMENT type (C23 6.7.3:
 *     "if a specification of an array type includes any type
 *     qualifiers, the element type is so qualified"); the array
 *     record itself is interned unqualified, which is the parser
 *     canonical form.
 *
 * INSTANCE MODEL: one live stack at a time (the singleton pattern
 * from src/interner.c). A second create while live is rejected with
 * NULL (the frozen contract, caller error, tested); destroy returns
 * the arena to a clean state, so destroy then create works.
 *
 * COMPLEXITY (C standard section 24.1): push is amortized O(1) with
 * a worst case O(n) doubling copy; count/get/rewind/reset are O(1);
 * apply is worst case O(n) in the op count for its three linear
 * passes plus the per level application walk, with O(n) auxiliary
 * space in the same arena, released before returning. Maximum
 * recursion depth is zero.
 *
 * No stdio, no malloc, no VLA, no recursion. All loops are bounded
 * by the op count or the level count; all size arithmetic is
 * checked.
 */

#include "declarator.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"

#include <stddef.h>

/*
 * Initial op capacity. 16 ops cover every ordinary declaration
 * (`int (*(*f)(int))(char)` is 9) below the first growth; growth is
 * checked doubling.
 */
#define SC_DECL_INITIAL_OPS 16u

/*
 * Largest usable op count. Indices are size_t here, but the apply
 * scratch stores depths and slot counts in uint32_t, so the range
 * length is capped at UINT32_MAX (over 96 GB of ops at 24 bytes
 * each; reported as the resource status long before any width can
 * wrap).
 */
#define SC_DECL_MAX_RANGE ((size_t)UINT32_MAX)

/*
 * Fatal diagnostic message for the sc_decl_stack_get contract abort
 * (an out of range index). The length is derived by sizeof, never
 * hand counted.
 */
static const char sc_decl_invalid_index_message[] =
    "declarator op stack index requested out of range";

typedef struct SC_DeclState {
    SC_DeclOp *ops;       /* live op sequence; growable arena array */
    size_t count;         /* live op count; the watermark protocol */
    size_t capacity;
    SC_Arena arena;       /* op array plus per call apply scratch */
} SC_DeclState;

static SC_DeclState sc_decl_instance;
static bool sc_decl_live;

/*
 * Natural layout check on LP64 (C standard section 18.2). The frozen
 * op record holds two pointer fields, one uint32_t payload, one
 * uint16_t kind, and one uint16_t qualifier word: 24 member bytes,
 * alignment 8, no padding.
 */
_Static_assert(sizeof(SC_DeclOp) == 24u,
               "natural LP64 size of SC_DeclOp is 24 bytes");

/* ---- helpers ---------------------------------------------------------- */

/*
 * Emits the fatal diagnostic for a caller contract abort. The
 * location is zeroed: the caller of a contract-violating call has no
 * trustworthy source position. O(1); allocates nothing.
 */
static void sc_decl_abort(const char *data, size_t length)
{
    SC_SourceLocation location;
    SC_String message;

    location.file_id = 0u;
    location.line = 0u;
    location.column = 0u;
    message.data = data;
    message.length = length;
    sc_diag_emit(SC_DIAG_FATAL, location, message);
}

/*
 * Doubles the op array. The superseded array stays in the arena
 * until destroy (bounded doubling series); the live sequence is
 * copied in one sc_memcpy and ops never move afterwards, so
 * watermarks (indices) and borrowed param_ids views stay valid.
 * count is bounded by the doubling schedule, so the copy byte count
 * cannot overflow size_t. Worst case O(n), amortized O(1) per push.
 */
static SC_Status sc_decl_grow(SC_DeclState *st)
{
    size_t new_capacity;
    size_t new_bytes;
    SC_DeclOp *new_ops;

    if (st->capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = st->capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_DeclOp), &new_bytes)) {
        return SC_OVERFLOW; /* the push growth check, header contract */
    }
    new_ops = (SC_DeclOp *)sc_arena_alloc_zero(&st->arena, new_bytes,
                                               _Alignof(SC_DeclOp));
    if (new_ops == NULL) {
        return SC_OUT_OF_MEMORY; /* old array and counts intact */
    }
    if (st->count != 0u) {
        sc_memcpy(new_ops, st->ops, st->count * sizeof(SC_DeclOp));
    }
    st->ops = new_ops;
    st->capacity = new_capacity;
    return SC_OK;
}

/*
 * One application step: applies a POINTER op to current. The only
 * C23 qualifier rule that can fire here is restrict on a pointer to
 * function (SC_DECL_E_QUAL_FUNC); const and volatile qualify the
 * pointer itself and are always legal. O(1).
 */
static SC_DeclStatus sc_decl_apply_pointer(const SC_DeclOp *op,
                                           uint32_t current,
                                           uint32_t *next)
{
    SC_TypeTable *types = sc_type_table_handle();
    const SC_Type *pointee;

    if (types == NULL) {
        return SC_DECL_E_RESOURCE; /* no live type table */
    }
    if ((op->qualifiers & SC_TYPE_QUAL_RESTRICT) != 0u) {
        pointee = sc_type_get(types, current);
        if (pointee == NULL) {
            return SC_DECL_E_RESOURCE; /* base id rejected by the table */
        }
        if (pointee->kind == (uint16_t)SC_TYPE_FUNCTION) {
            /* C23 6.7.4: restrict qualifies pointers to object or
             * incomplete types only, never a pointer to function. */
            return SC_DECL_E_QUAL_FUNC;
        }
    }
    if (sc_type_pointer(types, current, op->qualifiers, next) != SC_OK) {
        return SC_DECL_E_RESOURCE; /* table rejection, header taxonomy */
    }
    return SC_DECL_OK;
}

/*
 * One application step: applies an ARRAY op to current. Constraint
 * order: a function element is SC_DECL_E_ARRAY_OF_FUNCTION before
 * any qualifier folding; op qualifiers fold into the ELEMENT type
 * (C23 6.7.3) and restrict can only land on a pointer element
 * (SC_DECL_E_QUAL_RESTRICT); the element must be complete for a
 * sized or unsized array alike (only the outermost count may be
 * unknown, never the element). O(1).
 */
static SC_DeclStatus sc_decl_apply_array(const SC_DeclOp *op,
                                         uint32_t current,
                                         uint32_t *next)
{
    SC_TypeTable *types = sc_type_table_handle();
    const SC_Type *element;
    uint32_t element_id = current;

    if (types == NULL) {
        return SC_DECL_E_RESOURCE; /* no live type table */
    }
    element = sc_type_get(types, current);
    if (element == NULL) {
        return SC_DECL_E_RESOURCE; /* base id rejected by the table */
    }
    if (element->kind == (uint16_t)SC_TYPE_FUNCTION) {
        return SC_DECL_E_ARRAY_OF_FUNCTION;
    }
    if (op->qualifiers != SC_TYPE_QUAL_NONE) {
        if ((op->qualifiers & SC_TYPE_QUAL_RESTRICT) != 0u &&
            element->kind != (uint16_t)SC_TYPE_POINTER) {
            return SC_DECL_E_QUAL_RESTRICT; /* restrict on a non pointer */
        }
        if (sc_type_qualified(types, current, op->qualifiers,
                              &element_id) != SC_OK) {
            return SC_DECL_E_RESOURCE; /* table rejection */
        }
    }
    if (!sc_type_is_complete(types, element_id)) {
        /* C23: the element type of an array must be complete; only
         * the outermost count may be omitted (`int a[][3]` is fine,
         * `int a[][]` and `void a[3]` are not). */
        return SC_DECL_E_ARRAY_ELEMENT;
    }
    if (sc_type_array(types, element_id, op->aux_id,
                      SC_TYPE_QUAL_NONE, next) != SC_OK) {
        return SC_DECL_E_RESOURCE; /* table rejection or size overflow */
    }
    return SC_DECL_OK;
}

/*
 * One application step: applies a FUNCTION op to current. The return
 * type must not be an array or function (C23 6.7.7); the parameter
 * ids are the op's borrowed view and are copied into table storage
 * by sc_type_function. O(1) besides the table's copy.
 */
static SC_DeclStatus sc_decl_apply_function(const SC_DeclOp *op,
                                            uint32_t current,
                                            uint32_t *next)
{
    SC_TypeTable *types = sc_type_table_handle();
    const SC_Type *ret;

    if (types == NULL) {
        return SC_DECL_E_RESOURCE; /* no live type table */
    }
    ret = sc_type_get(types, current);
    if (ret == NULL) {
        return SC_DECL_E_RESOURCE; /* base id rejected by the table */
    }
    if (ret->kind == (uint16_t)SC_TYPE_ARRAY) {
        return SC_DECL_E_RETURN_ARRAY;
    }
    if (ret->kind == (uint16_t)SC_TYPE_FUNCTION) {
        return SC_DECL_E_RETURN_FUNCTION;
    }
    if (op->param_ids == NULL && op->param_count != 0u) {
        return SC_DECL_E_SYNTAX; /* malformed FUNCTION op, caller bug */
    }
    /*
     * Qualifier rules on a function type (probed against GCC 14.2
     * -std=c23 -pedantic-errors): restrict on a function type is the
     * combination C23 still forbids ("invalid use of 'restrict'");
     * const and volatile on function types became defined in C23
     * (the qualifiers are dropped from the function's value
     * conversion), so only restrict is diagnosed here.
     */
    if ((op->qualifiers & SC_TYPE_QUAL_RESTRICT) != 0u) {
        return SC_DECL_E_QUAL_FUNC;
    }
    if (sc_type_function(types, current, op->param_ids, op->param_count,
                         next) != SC_OK) {
        return SC_DECL_E_RESOURCE; /* table rejection, header taxonomy */
    }
    return SC_DECL_OK;
}

/* ---- public interface -------------------------------------------------- */

SC_DeclStack *sc_decl_stack_create(void)
{
    SC_DeclState *st = &sc_decl_instance;
    size_t op_bytes;
    SC_DeclOp *ops;

    /* The frozen contract rejects a second create while live. */
    if (sc_decl_live) {
        return NULL;
    }
    if (sc_arena_init(&st->arena, 0u, 0u) != SC_OK) {
        return NULL;
    }
    if (!sc_checked_mul((size_t)SC_DECL_INITIAL_OPS, sizeof(SC_DeclOp),
                        &op_bytes)) {
        sc_arena_destroy(&st->arena);
        return NULL;
    }
    ops = (SC_DeclOp *)sc_arena_alloc_zero(&st->arena, op_bytes,
                                           _Alignof(SC_DeclOp));
    if (ops == NULL) {
        sc_arena_destroy(&st->arena);
        return NULL;
    }
    st->ops = ops;
    st->count = 0u;
    st->capacity = SC_DECL_INITIAL_OPS;
    sc_decl_live = true;
    return (SC_DeclStack *)st;
}

void sc_decl_stack_destroy(SC_DeclStack *stack)
{
    /*
     * The frozen header contract: "a NULL argument is a no
     * operation". Unlike the interner's destroy(NULL)-releases-live
     * recycle rule, the parser owns its stack explicitly (it only
     * destroys the handle it created or borrowed), so a NULL call
     * never releases state.
     */
    if (stack == NULL) {
        return;
    }
    if (!sc_decl_live) {
        return; /* nothing to release; destroy is idempotent */
    }
    sc_arena_destroy(&sc_decl_instance.arena);
    sc_decl_instance.ops = NULL;
    sc_decl_instance.count = 0u;
    sc_decl_instance.capacity = 0u;
    sc_decl_live = false;
}

SC_DeclStack *sc_decl_stack_singleton(void)
{
    /* The documented M4 accessor: the live handle or NULL. */
    return sc_decl_live ? (SC_DeclStack *)&sc_decl_instance : NULL;
}

SC_Status sc_decl_stack_reset(SC_DeclStack *stack)
{
    SC_DeclState *st = &sc_decl_instance;

    if (stack == NULL || !sc_decl_live) {
        return SC_INVALID_ARGUMENT;
    }
    st->count = 0u; /* arena capacity retained for reuse */
    return SC_OK;
}

size_t sc_decl_stack_count(const SC_DeclStack *stack)
{
    const SC_DeclState *st = &sc_decl_instance;

    (void)stack; /* single instance: the handle is not the state */
    return sc_decl_live ? st->count : 0u;
}

SC_Status sc_decl_stack_push(SC_DeclStack *stack, const SC_DeclOp *op)
{
    SC_DeclState *st = &sc_decl_instance;

    if (stack == NULL || op == NULL || !sc_decl_live) {
        return SC_INVALID_ARGUMENT;
    }
    /* Kind bits are NOT validated here: the header taxonomy makes an
     * unknown op kind the applier's SC_DECL_E_SYNTAX (a caller bug
     * the tests must catch), so push copies every op verbatim and
     * apply diagnoses. */
    if (st->count == st->capacity) {
        SC_Status growth = sc_decl_grow(st);

        if (growth != SC_OK) {
            return growth; /* live sequence preserved */
        }
    }
    st->ops[st->count] = *op; /* copy semantics, header contract */
    st->count++;
    return SC_OK;
}

const SC_DeclOp *sc_decl_stack_get(const SC_DeclStack *stack, size_t i)
{
    const SC_DeclState *st = &sc_decl_instance;

    (void)stack; /* single instance: the handle is not the state */
    if (!sc_decl_live || i >= st->count) {
        /* Caller contract violation (header: "aborts the contract").
         * The defensive behavior is a fatal diagnostic plus NULL, the
         * src/symbol.c pattern; there is no stdio abort path here. */
        sc_decl_abort(sc_decl_invalid_index_message,
                      sizeof(sc_decl_invalid_index_message) - 1u);
        return NULL;
    }
    return &st->ops[i];
}

SC_Status sc_decl_stack_rewind(SC_DeclStack *stack, size_t mark)
{
    SC_DeclState *st = &sc_decl_instance;

    if (stack == NULL || !sc_decl_live || mark > st->count) {
        return SC_INVALID_ARGUMENT;
    }
    st->count = mark; /* the watermark protocol step, header contract */
    return SC_OK;
}

SC_DeclStatus sc_declarator_apply(SC_DeclStack *stack, size_t lo,
                                  size_t hi, uint32_t base_type_id,
                                  uint32_t *out_type_id,
                                  uint32_t *out_name_id)
{
    SC_DeclState *st = &sc_decl_instance;
    SC_TypeTable *types;
    SC_ArenaMark mark;
    uint32_t *depths = NULL;       /* one depth per op in the range */
    uint32_t *ptr_slots = NULL;    /* per level pointer op indices */
    uint32_t *suf_slots = NULL;    /* per level array/function op
                                     indices, in reverse token order */
    size_t *ptr_base = NULL;       /* per level slot start (prefix sum) */
    size_t *ptr_fill = NULL;       /* per level running fill count */
    size_t *suf_base = NULL;
    size_t *suf_fill = NULL;
    size_t range;
    size_t levels = 0u;
    size_t total_ptrs = 0u;
    size_t total_sufs = 0u;
    size_t i;
    size_t depth = 0u;
    bool saw_ident = false;
    uint32_t name_id = 0u;
    uint32_t current = base_type_id;
    SC_DeclStatus result = SC_DECL_OK;

    if (stack == NULL || out_type_id == NULL || !sc_decl_live) {
        /* NULL out_type_id is a contract violation (header: test
         * builds assert); the defensive path is the fatal diagnostic
         * of the module's abort helper. */
        sc_decl_abort(sc_decl_invalid_index_message,
                      sizeof(sc_decl_invalid_index_message) - 1u);
        return SC_DECL_E_SYNTAX;
    }
    if (lo > hi || hi > st->count) {
        return SC_DECL_E_SYNTAX; /* range outside the live sequence */
    }
    range = hi - lo;
    /*
     * The scratch slots store ABSOLUTE op indexes as uint32 (review
     * board W4-R1 F9): the range length cap alone left lo >= 2^32
     * truncating in the casts below. The absolute cap makes the
     * width check true as written.
     */
    if (range == 0u || hi > SC_DECL_MAX_RANGE) {
        return SC_DECL_E_SYNTAX; /* empty range; or index width */
    }
    types = sc_type_table_handle();
    if (types == NULL || sc_type_get(types, base_type_id) == NULL) {
        /* The base type id must already exist in the table (header
         * contract); its rejection is the resource class. */
        return SC_DECL_E_RESOURCE;
    }

    /*
     * Scratch phase. Everything below is allocated between the mark
     * and the rewind at the end, so no per-call storage survives and
     * the op array (allocated before the mark) is untouched.
     */
    mark = sc_arena_mark(&st->arena);
    depths = (uint32_t *)sc_arena_alloc(&st->arena,
                                        range * sizeof(uint32_t),
                                        _Alignof(uint32_t));
    /* The per level arrays are sized after pass one counts the
     * levels; the casts below keep -Wconversion clean. */
    if (depths == NULL) {
        result = SC_DECL_E_RESOURCE;
        goto done;
    }

    /* Pass one: depths, marker balance, IDENT collection, and the
     * per level pointer/suffix counts (level count discovered). */
    for (i = 0u; i < range; ++i) {
        const SC_DeclOp *op = &st->ops[lo + i];

        switch ((SC_DeclOpKind)op->kind) {
        case SC_DECL_OP_LPAREN:
            depths[i] = (uint32_t)depth;
            depth++;
            if (depth > levels) {
                levels = depth;
            }
            break;
        case SC_DECL_OP_RPAREN:
            if (depth == 0u) {
                result = SC_DECL_E_SYNTAX; /* unbalanced range */
                goto done;
            }
            depth--;
            depths[i] = (uint32_t)depth;
            break;
        case SC_DECL_OP_IDENT:
            if (saw_ident) {
                result = SC_DECL_E_SYNTAX; /* more than one IDENT */
                goto done;
            }
            saw_ident = true;
            name_id = op->aux_id;
            depths[i] = (uint32_t)depth;
            break;
        case SC_DECL_OP_POINTER:
        case SC_DECL_OP_ARRAY:
        case SC_DECL_OP_FUNCTION:
            depths[i] = (uint32_t)depth;
            if ((size_t)depths[i] + 1u > levels) {
                levels = (size_t)depths[i] + 1u;
            }
            break;
        default:
            result = SC_DECL_E_SYNTAX; /* unknown op kind, caller bug */
            goto done;
        }
    }
    if (depth != 0u) {
        result = SC_DECL_E_SYNTAX; /* unbalanced range */
        goto done;
    }
    /*
     * A range consisting of only the IDENT op (the plain scalar
     * declaration `int x;`) drives every level counter to zero, but
     * the per level scratch below indexes with level 0; one level
     * floor keeps that allocation non empty (a zero byte arena
     * request returns NULL, which must stay a resource signal).
     */
    if (levels < 1u) {
        levels = 1u;
    }

    /*
     * Empty group check (pass one and a half, linear): every paren
     * group must contain at least one constructor or identifier, or
     * a non empty inner group. `int ()` is a C23 syntax error (GCC:
     * expected identifier before ')'), and the parser never pushes
     * an empty marker pair, so an empty group is a caller bug class
     * under SC_DECL_E_SYNTAX. A successfully closed group counts as
     * content for its parent group, so `int ((x))` stays valid.
     */
    {
        bool *content;

        content = (bool *)sc_arena_alloc_zero(
            &st->arena, (levels + 1u) * sizeof(bool), _Alignof(bool));
        if (content == NULL) {
            result = SC_DECL_E_RESOURCE;
            goto done;
        }
        for (i = 0u; i < range; ++i) {
            uint16_t kind = st->ops[lo + i].kind;

            if (kind == (uint16_t)SC_DECL_OP_LPAREN) {
                content[depths[i] + 1u] = false;
            } else if (kind == (uint16_t)SC_DECL_OP_RPAREN) {
                if (!content[depths[i] + 1u]) {
                    result = SC_DECL_E_SYNTAX; /* empty group */
                    goto done;
                }
                content[depths[i]] = true;
            } else {
                content[depths[i]] = true;
            }
        }
    }

    /* Level scratch: one base and one fill counter per level, for
     * the pointer bucket and the suffix bucket. levels <= range, so
     * the byte counts below cannot overflow size_t. */
    ptr_base = (size_t *)sc_arena_alloc_zero(&st->arena,
                                             levels * sizeof(size_t),
                                             _Alignof(size_t));
    ptr_fill = (size_t *)sc_arena_alloc_zero(&st->arena,
                                             levels * sizeof(size_t),
                                             _Alignof(size_t));
    suf_base = (size_t *)sc_arena_alloc_zero(&st->arena,
                                             levels * sizeof(size_t),
                                             _Alignof(size_t));
    suf_fill = (size_t *)sc_arena_alloc_zero(&st->arena,
                                             levels * sizeof(size_t),
                                             _Alignof(size_t));
    if (ptr_base == NULL || ptr_fill == NULL || suf_base == NULL ||
        suf_fill == NULL) {
        result = SC_DECL_E_RESOURCE;
        goto done;
    }

    /* Count pass: slot totals per level. */
    for (i = 0u; i < range; ++i) {
        uint16_t kind = st->ops[lo + i].kind;
        size_t level = depths[i];

        if (kind == (uint16_t)SC_DECL_OP_POINTER) {
            if (!sc_checked_add(ptr_base[level], 1u,
                                &ptr_base[level])) {
                result = SC_DECL_E_RESOURCE;
                goto done;
            }
        } else if (kind == (uint16_t)SC_DECL_OP_ARRAY ||
                   kind == (uint16_t)SC_DECL_OP_FUNCTION) {
            if (!sc_checked_add(suf_base[level], 1u,
                                &suf_base[level])) {
                result = SC_DECL_E_RESOURCE;
                goto done;
            }
        }
    }
    /* Prefix sums: counts become slot starts. */
    {
        size_t ptr_running = 0u;
        size_t suf_running = 0u;
        size_t level;

        for (level = 0u; level < levels; ++level) {
            size_t ptr_count = ptr_base[level];
            size_t suf_count = suf_base[level];

            ptr_base[level] = ptr_running;
            ptr_running += ptr_count;
            suf_base[level] = suf_running;
            suf_running += suf_count;
        }
        total_ptrs = ptr_running;
        total_sufs = suf_running;
    }

    /*
     * The two index buckets allocate at least one element: a zero
     * byte arena request returns NULL with SC_OK, and the pad keeps
     * the NULL test below a genuine resource test. The buckets are
     * only read up to their per level fill counts, so the pad is
     * never dereferenced.
     */
    ptr_slots = (uint32_t *)sc_arena_alloc(
        &st->arena, ((total_ptrs == 0u) ? 1u : total_ptrs) *
                        sizeof(uint32_t),
        _Alignof(uint32_t));
    if (ptr_slots == NULL) {
        result = SC_DECL_E_RESOURCE;
        goto done;
    }
    if (total_sufs != 0u) {
        suf_slots = (uint32_t *)sc_arena_alloc(&st->arena,
                                               total_sufs *
                                                   sizeof(uint32_t),
                                               _Alignof(uint32_t));
        if (suf_slots == NULL) {
            result = SC_DECL_E_RESOURCE;
            goto done;
        }
    }
    {
        /*
         * Fill pass: ascending over the range fills each level's
         * pointer slots in token order; descending over the range
         * fills each level's suffix slots in reverse token order.
         * Two more linear passes; no nested scan.
         */
        for (i = 0u; i < range; ++i) {
            if (st->ops[lo + i].kind == (uint16_t)SC_DECL_OP_POINTER) {
                size_t level = depths[i];

                ptr_slots[ptr_base[level] + ptr_fill[level]] =
                    (uint32_t)(lo + i);
                ptr_fill[level]++;
            }
        }
        for (i = range; i > 0u; --i) {
            uint16_t kind = st->ops[lo + i - 1u].kind;

            if (kind == (uint16_t)SC_DECL_OP_ARRAY ||
                kind == (uint16_t)SC_DECL_OP_FUNCTION) {
                size_t level = depths[i - 1u];

                suf_slots[suf_base[level] + suf_fill[level]] =
                    (uint32_t)(lo + i - 1u);
                suf_fill[level]++;
            }
        }

        /* Application: level 0 (outermost) to the maximum depth. */
        for (i = 0u; i < levels && result == SC_DECL_OK; ++i) {
            size_t slot;

            for (slot = 0u; slot < ptr_fill[i]; ++slot) {
                const SC_DeclOp *op = &st->ops[ptr_slots[ptr_base[i] +
                                                       slot]];

                result = sc_decl_apply_pointer(op, current, &current);
                if (result != SC_DECL_OK) {
                    break;
                }
            }
            for (slot = 0u; result == SC_DECL_OK && slot < suf_fill[i];
                 ++slot) {
                const SC_DeclOp *op = &st->ops[suf_slots[suf_base[i] +
                                                       slot]];

                if (op->kind == (uint16_t)SC_DECL_OP_ARRAY) {
                    result = sc_decl_apply_array(op, current, &current);
                } else {
                    result = sc_decl_apply_function(op, current,
                                                    &current);
                }
            }
        }
    }

done:
    if (result == SC_DECL_OK) {
        *out_type_id = current;
        if (out_name_id != NULL) {
            *out_name_id = name_id; /* 0 for abstract declarators */
        }
    }
    (void)sc_arena_rewind(&st->arena, mark); /* scratch released */
    return result;
}
