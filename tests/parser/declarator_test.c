#include "declarator.h"
#include "interner.h"
#include "scstd/diagnostic.h"
#include "test_harness.h"

#include <stddef.h>
#include <unistd.h>
/*
 * Declarator operation engine tests (src/declarator.h contract;
 * design sections 2.3 declarators, 3.2, 3.6 watermark protocol;
 * C23 6.7.5 declarators, 6.7.6 derived declarators, 6.7.3 type
 * qualifiers).
 *
 * The engine is driven exactly the way the M4 parser drives it: ops
 * are pushed one per declarator constructor onto the singleton stack
 * and sc_declarator_apply constructs the derived type over a base
 * type id from the type table. Every op kind is exercised alone,
 * every binding order battery form from the plan is applied and the
 * resulting type shape is verified by walking sc_type_get,
 * sc_type_array_elements, and sc_type_function_params, and every
 * SC_DeclStatus in the taxonomy is reached by a minimal op sequence.
 *
 * Constraint expectations were cross checked against GCC 14.2 with
 * -std=c23 -fsyntax-only probes (scripts/scratch-a2): `int f(void)[3]`
 * is reported as a function returning an array (the applier applies
 * suffix constructors in reverse token order, so the [FUNCTION, ARRAY]
 * sequence reaches SC_DECL_E_RETURN_ARRAY), `int f[3](void)` is an
 * array of functions, and C23 accepts const and volatile qualified
 * function types (a change from C17, where GCC pedantically forbade
 * every qualified function type) but still rejects restrict on a
 * function type, which is the qualifier combination encoded as
 * SC_DECL_E_QUAL_FUNC. Qualifiers on ARRAY ops qualify the element
 * type per C23 6.7.3, so the array record itself stays unqualified.
 *
 * Watermark rewind note: the watermark protocol requires a rewind
 * to a recorded mark after a nested parameter range is applied.
 * src/declarator.h gained sc_decl_stack_rewind and
 * sc_decl_stack_handle as recorded M4 contract extensions while
 * this suite was written; the watermark tests below drive the
 * extension exactly as the parser does and also cover its invalid
 * argument paths.
 *
 * Every test creates the interner, the type table, and the op stack
 * singletons fresh and destroys them in reverse order at the end.
 * No heap, no stdio, no recursion: the counting diagnostic sink is
 * the only side channel, exactly like tests/types/type_test.c. The
 * abort contract paths (sc_decl_stack_get out of range, NULL
 * out_type_id) follow the codebase's defensive convention observed
 * in src/interner.c sc_interner_spelling: a fatal diagnostic plus a
 * defensive return, so the sink observes each violation.
 *
 * <string.h> is not included: local helpers avoid libc entirely.
 */

static uint32_t test_diag_errors;
static char test_last_message[160];
static size_t test_last_message_len;

static size_t decl_strlen(const char *s)
{
    size_t length = 0u;

    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String str(const char *s)
{
    SC_String out;

    out.data = s;
    out.length = decl_strlen(s);
    return out;
}

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    size_t i;
    size_t n = message.length;
    const char *bytes = message.data != NULL ? message.data : "";

    (void)location;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        test_diag_errors++;
        if (n > sizeof(test_last_message)) {
            n = sizeof(test_last_message);
        }
        for (i = 0u; i < n; ++i) {
            test_last_message[i] = bytes[i];
        }
        test_last_message_len = n;
    }
}

static void decl_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);

    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
    test_last_message_len = 0u;
}

/* ---- singletons and push/apply helpers --------------------------------- */

static void decl_create(SC_Interner **in, SC_TypeTable **types,
                        SC_DeclStack **stack)
{
    *in = sc_interner_create();
    *types = sc_type_table_create();
    *stack = sc_decl_stack_create();
    SC_TEST_ASSERT(*in != NULL);
    SC_TEST_ASSERT(*types != NULL);
    SC_TEST_ASSERT(*stack != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(*stack), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(*types),
                          (uint64_t)SC_TYPE_ID_BUILTIN_LAST);
}

/* Destroy order is the reverse of creation. All three are no ops on
 * a NULL argument or a dead singleton. */
static void decl_destroy(SC_Interner *in, SC_TypeTable *types,
                         SC_DeclStack *stack)
{
    sc_decl_stack_destroy(stack);
    sc_type_table_destroy(types);
    sc_interner_destroy(in);
}

static void intern_name(SC_Interner *in, const char *spelling, uint32_t *id)
{
    SC_TEST_ASSERT(sc_interner_intern(in, str(spelling), id) == SC_OK);
    SC_TEST_ASSERT(*id != 0u);
}

static void push_pointer(SC_DeclStack *s, uint16_t qualifiers)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_POINTER;
    op.qualifiers = qualifiers;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_array(SC_DeclStack *s, uint32_t count, uint16_t qualifiers)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = count;
    op.kind = (uint16_t)SC_DECL_OP_ARRAY;
    op.qualifiers = qualifiers;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_function(SC_DeclStack *s, const uint32_t *param_ids,
                          size_t param_count)
{
    SC_DeclOp op;

    op.param_ids = param_ids;
    op.param_count = param_count;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_FUNCTION;
    op.qualifiers = SC_TYPE_QUAL_NONE;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

/* A FUNCTION op carrying qualifier bits is the engine level encoding
 * of a qualified function type; restrict is the combination C23
 * still forbids there (GCC probe: error: invalid use of 'restrict'). */
static void push_function_qualified(SC_DeclStack *s, const uint32_t *param_ids,
                                    size_t param_count, uint16_t qualifiers)
{
    SC_DeclOp op;

    op.param_ids = param_ids;
    op.param_count = param_count;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_FUNCTION;
    op.qualifiers = qualifiers;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_lparen(SC_DeclStack *s)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_LPAREN;
    op.qualifiers = SC_TYPE_QUAL_NONE;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_rparen(SC_DeclStack *s)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_RPAREN;
    op.qualifiers = SC_TYPE_QUAL_NONE;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_ident(SC_DeclStack *s, uint32_t name_id)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = name_id;
    op.kind = (uint16_t)SC_DECL_OP_IDENT;
    op.qualifiers = SC_TYPE_QUAL_NONE;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void push_bogus_kind(SC_DeclStack *s)
{
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = 0u;
    op.kind = (uint16_t)9999u; /* not a SC_DeclOpKind */
    op.qualifiers = SC_TYPE_QUAL_NONE;
    SC_TEST_ASSERT(sc_decl_stack_push(s, &op) == SC_OK);
}

static void apply_ok(SC_DeclStack *s, size_t lo, size_t hi, uint32_t base,
                     uint32_t *type_id, uint32_t *name_id)
{
    SC_DeclStatus status = sc_declarator_apply(s, lo, hi, base, type_id,
                                               name_id);

    SC_TEST_ASSERT(status == SC_DECL_OK);
    SC_TEST_ASSERT(*type_id != 0u);
}

static void apply_fail(SC_DeclStack *s, size_t lo, size_t hi, uint32_t base,
                       SC_DeclStatus expected)
{
    uint32_t type_id = 0u;
    SC_DeclStatus status = sc_declarator_apply(s, lo, hi, base, &type_id,
                                               NULL);

    SC_TEST_ASSERT(status == expected);
    /* a rejected range constructs nothing */
    SC_TEST_ASSERT(type_id == 0u);
}

/* ---- type shape predicates ---------------------------------------------- */

static bool shape_pointer(SC_TypeTable *t, uint32_t id, uint32_t pointee,
                          uint16_t qualifiers)
{
    const SC_Type *record = sc_type_get(t, id);

    return record != NULL && record->kind == (uint16_t)SC_TYPE_POINTER &&
           record->base_type == pointee &&
           record->qualifiers == qualifiers &&
           record->size == 8u && record->alignment == 8u;
}

static bool shape_array(SC_TypeTable *t, uint32_t id, uint32_t element,
                        uint32_t count, uint16_t qualifiers)
{
    const SC_Type *record = sc_type_get(t, id);

    if (record == NULL || record->kind != (uint16_t)SC_TYPE_ARRAY ||
        record->base_type != element || record->qualifiers != qualifiers) {
        return false;
    }
    return sc_type_array_elements(t, id) == count;
}

static bool shape_function(SC_TypeTable *t, uint32_t id, uint32_t ret,
                           const uint32_t *params, size_t param_count)
{
    uint32_t got[8];
    size_t count = 0u;
    size_t i;
    const SC_Type *record = sc_type_get(t, id);

    if (record == NULL || record->kind != (uint16_t)SC_TYPE_FUNCTION ||
        record->base_type != ret) {
        return false;
    }
    if (param_count > 8u) {
        return false;
    }
    if (sc_type_function_params(t, id, got, 8u, &count) != SC_OK) {
        return false;
    }
    if (count != param_count) {
        return false;
    }
    for (i = 0u; i < param_count; ++i) {
        if (got[i] != params[i]) {
            return false;
        }
    }
    return true;
}

/* Interns one derived type with the type table constructors; used to
 * build the expected id of a battery case so the applier output can
 * be compared against the canonical record. */
static void expect_pointer(SC_TypeTable *t, uint32_t base, uint16_t quals,
                           uint32_t *id)
{
    SC_TEST_ASSERT(sc_type_pointer(t, base, quals, id) == SC_OK);
}

static void expect_array(SC_TypeTable *t, uint32_t element, uint32_t count,
                         uint16_t quals, uint32_t *id)
{
    SC_TEST_ASSERT(sc_type_array(t, element, count, quals, id) == SC_OK);
}

static void expect_function(SC_TypeTable *t, uint32_t ret,
                            const uint32_t *params, size_t count, uint32_t *id)
{
    SC_TEST_ASSERT(sc_type_function(t, ret, params, count, id) == SC_OK);
}

static void expect_tag(SC_TypeTable *t, SC_TypeKind kind, uint32_t *id)
{
    SC_TEST_ASSERT(sc_type_tag(t, kind, id) == SC_OK);
}

static void expect_qualified(SC_TypeTable *t, uint32_t base, uint16_t quals,
                             uint32_t *id)
{
    SC_TEST_ASSERT(sc_type_qualified(t, base, quals, id) == SC_OK);
}

/* ---- singleton lifecycle ------------------------------------------------ */

static void create_destroy_recreate(void)
{
    /* The stack follows the codebase singleton pattern: create,
     * destroy, and a clean second create with an empty stack. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *a = NULL;
    SC_DeclStack *b = NULL;

    decl_create(&in, &types, &a);
    decl_destroy(in, types, a);
    in = NULL;
    types = NULL;

    in = sc_interner_create();
    types = sc_type_table_create();
    b = sc_decl_stack_create();
    SC_TEST_ASSERT(b != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(b), 0u);
    decl_destroy(in, types, b);
}

static void second_create_rejected(void)
{
    /* A second create while the singleton exists is a caller error
     * and returns NULL (header contract, tested). The result is
     * captured and cleanup runs before the assert so a wrong
     * implementation cannot leak the singletons into later tests. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    SC_DeclStack *second = NULL;

    decl_create(&in, &types, &stack);
    second = sc_decl_stack_create();
    decl_destroy(in, types, stack);
    SC_TEST_ASSERT(second == NULL);
}

static void destroy_null_noop(void)
{
    /* destroy(NULL) is a no operation and must not release the live
     * singleton; destroy of the handle does. Liveness is probed
     * through the handle accessor so a failure cannot leak the
     * singletons into later tests: cleanup runs before the assert. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    bool survived;

    decl_create(&in, &types, &stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    sc_decl_stack_destroy(NULL);
    survived = sc_decl_stack_singleton() == stack;
    decl_destroy(in, types, stack);
    SC_TEST_ASSERT(survived);
    SC_TEST_ASSERT(sc_decl_stack_singleton() == NULL);
    /* a destroy after release is a no operation on dead state */
    sc_decl_stack_destroy(NULL);
    SC_TEST_ASSERT(sc_decl_stack_singleton() == NULL);
}

static void reset_empties_and_reuses(void)
{
    /* reset empties the stack; the retained capacity is reused by the
     * next push/apply cycle on the same singleton. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 3u);
    SC_TEST_ASSERT(sc_decl_stack_reset(stack) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 0u);

    /* the stack still works after the reset */
    push_pointer(stack, SC_TYPE_QUAL_CONST);
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, p);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_CONST));
    decl_destroy(in, types, stack);
}

static void push_get_round_trip(void)
{
    /* push copies the op; get returns the stored op for every index;
   * the count is the push watermark. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    const SC_DeclOp *op = NULL;
    uint32_t p = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, SC_TYPE_QUAL_CONST);
    push_ident(stack, p);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 2u);

    op = sc_decl_stack_get(stack, 0u);
    SC_TEST_ASSERT(op != NULL);
    SC_TEST_ASSERT_EQ_U64(op->kind, SC_DECL_OP_POINTER);
    SC_TEST_ASSERT_EQ_U64(op->qualifiers, SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(op->aux_id, 0u);

    op = sc_decl_stack_get(stack, 1u);
    SC_TEST_ASSERT(op != NULL);
    SC_TEST_ASSERT_EQ_U64(op->kind, SC_DECL_OP_IDENT);
    SC_TEST_ASSERT_EQ_U64(op->aux_id, p);
    decl_destroy(in, types, stack);
}

static void push_null_rejected(void)
{
    /* NULL stack or NULL op is rejected with SC_INVALID_ARGUMENT and
     * preserves the live sequence (codebase convention for NULL
     * arguments). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    SC_DeclOp op;

    op.param_ids = NULL;
    op.param_count = 0u;
    op.aux_id = 0u;
    op.kind = (uint16_t)SC_DECL_OP_POINTER;
    op.qualifiers = SC_TYPE_QUAL_NONE;

    decl_create(&in, &types, &stack);
    SC_TEST_ASSERT(sc_decl_stack_push(NULL, &op) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_decl_stack_push(stack, NULL) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 0u);
    decl_destroy(in, types, stack);
}

static void reset_null_rejected(void)
{
    SC_TEST_ASSERT(sc_decl_stack_reset(NULL) == SC_INVALID_ARGUMENT);
}

/* ---- single op kinds ---------------------------------------------------- */

static void op_pointer_alone(void)
{
    /* `int *` as an abstract declarator: one POINTER op, no IDENT, so
     * the name is 0 and the type is pointer to int. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;
    uint32_t name_id = 1u; /* must be overwritten with 0 */

    decl_create(&in, &types, &stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 1u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, 0u);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_NONE));
    decl_destroy(in, types, stack);
}

static void op_pointer_named(void)
{
    /* `int *p` */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, p);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_NONE));
    decl_destroy(in, types, stack);
}

static void op_pointer_const(void)
{
    /* `int * const p`: the qualifier is on the pointer itself. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, SC_TYPE_QUAL_CONST);
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_CONST));
    decl_destroy(in, types, stack);
}

static void op_pointer_volatile(void)
{
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, SC_TYPE_QUAL_VOLATILE);
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_VOLATILE));
    decl_destroy(in, types, stack);
}

static void op_pointer_const_volatile(void)
{
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_pointer(stack, (uint16_t)(SC_TYPE_QUAL_CONST |
                                   SC_TYPE_QUAL_VOLATILE));
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 (uint16_t)(SC_TYPE_QUAL_CONST |
                                             SC_TYPE_QUAL_VOLATILE)));
    decl_destroy(in, types, stack);
}

static void op_pointer_to_qualified_pointee(void)
{
    /* `const int *p`: the pointee record carries the qualifier and
     * the pointer record itself stays unqualified. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t const_int = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_qualified(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_CONST,
                     &const_int);
    expect_pointer(types, const_int, SC_TYPE_QUAL_NONE, &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    apply_ok(stack, 0u, 2u, const_int, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void op_array_sized(void)
{
    /* `int p[3]` */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    const SC_Type *record = NULL;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_ident(stack, p);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_array(types, type_id, (uint32_t)SC_TYPE_ID_INT, 3u,
                               SC_TYPE_QUAL_NONE));
    record = sc_type_get(types, type_id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->size, 12u);       /* 3 * 4 bytes */
    SC_TEST_ASSERT_EQ_U64(record->alignment, 4u);
    SC_TEST_ASSERT(sc_type_is_complete(types, type_id));
    decl_destroy(in, types, stack);
}

static void op_array_incomplete(void)
{
    /* `int p[]`: SC_TYPE_ARRAY_INCOMPLETE element count. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    const SC_Type *record = NULL;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_ident(stack, p);
    push_array(stack, SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_array(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                               SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE));
    record = sc_type_get(types, type_id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->size, 0u);
    SC_TEST_ASSERT(!sc_type_is_complete(types, type_id));
    decl_destroy(in, types, stack);
}

static void op_array_zero_length(void)
{
    /* A zero length is a distinct complete record in the type table;
     * the engine passes it through (the parser level zero length
     * array is a separate C23 constraint question and is not encoded
     * here). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 0u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_array(types, type_id, (uint32_t)SC_TYPE_ID_INT, 0u,
                               SC_TYPE_QUAL_NONE));
    SC_TEST_ASSERT(sc_type_is_complete(types, type_id));
    decl_destroy(in, types, stack);
}

static void op_function_zero_params(void)
{
    /* `int p()`: FUNCTION op with no parameters at all. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_function(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                  NULL, 0u));
    decl_destroy(in, types, stack);
}

static void op_function_void_normalized(void)
{
    /* `int p(void)`: a single void parameter is normalized to a zero
     * parameter list, so both op spellings intern one record. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t params[1];
    uint32_t via_void = 0u;
    uint32_t via_empty = 0u;

    decl_create(&in, &types, &stack);
    params[0] = (uint32_t)SC_TYPE_ID_VOID;
    push_ident(stack, 1u);
    push_function(stack, params, 1u);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &via_void, NULL);
    SC_TEST_ASSERT(shape_function(types, via_void, (uint32_t)SC_TYPE_ID_INT,
                                  NULL, 0u));

    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 2u, 4u, (uint32_t)SC_TYPE_ID_INT, &via_empty, NULL);
    SC_TEST_ASSERT_EQ_U64(via_void, via_empty);
    decl_destroy(in, types, stack);
}

static void op_function_n_params(void)
{
    /* `int p(char, double, int)`: three parameters round trip through
     * sc_type_function_params in declaration order. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t params[3];
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    params[0] = (uint32_t)SC_TYPE_ID_CHAR;
    params[1] = (uint32_t)SC_TYPE_ID_DOUBLE;
    params[2] = (uint32_t)SC_TYPE_ID_INT;
    push_ident(stack, 1u);
    push_function(stack, params, 3u);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_LONG, &type_id, NULL);
    SC_TEST_ASSERT(shape_function(types, type_id, (uint32_t)SC_TYPE_ID_LONG,
                                  params, 3u));
    decl_destroy(in, types, stack);
}

static void op_function_abstract(void)
{
    /* `int (void)` without a name: abstract function type. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;
    uint32_t name_id = 1u;

    decl_create(&in, &types, &stack);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 1u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, 0u);
    SC_TEST_ASSERT(shape_function(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                  NULL, 0u));
    decl_destroy(in, types, stack);
}

static void op_ident_alone(void)
{
    /* `int p`: the IDENT op alone passes the base type through and
     * reports the name. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_ident(stack, p);
    apply_ok(stack, 0u, 1u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, p);
    SC_TEST_ASSERT_EQ_U64(type_id, (uint64_t)SC_TYPE_ID_INT);
    decl_destroy(in, types, stack);
}

static void op_ident_out_name_null(void)
{
    /* out_name_id may be NULL: every named and abstract form applies
     * without it. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    push_ident(stack, 7u);
    push_array(stack, 2u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_CHAR, &type_id, NULL);
    SC_TEST_ASSERT(shape_array(types, type_id, (uint32_t)SC_TYPE_ID_CHAR, 2u,
                               SC_TYPE_QUAL_NONE));
    decl_destroy(in, types, stack);
}

static void op_abstract_name_zero(void)
{
    /* `int (*)[3]`: parenthesized abstract pointer to array. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t arr = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 1u;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 3u, SC_TYPE_QUAL_NONE,
                 &arr);
    expect_pointer(types, arr, SC_TYPE_QUAL_NONE, &expected);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_rparen(stack);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 4u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, 0u);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

/* ---- binding order battery ---------------------------------------------- */

static void binding_int_pointer(void)
{
    /* int *p */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, p);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void binding_pointer_array(void)
{
    /* int *p[3]: p is an array of 3 pointers to int. The POINTER is a
     * prefix op and the ARRAY is a suffix op; the applier applies the
     * level's pointer ops first and the suffix ops in reverse token
     * order, which reproduces the C binding precedence. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t ptr_int = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &ptr_int);
    expect_array(types, ptr_int, 3u, SC_TYPE_QUAL_NONE, &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_array(types, type_id, ptr_int, 3u,
                               SC_TYPE_QUAL_NONE));
    decl_destroy(in, types, stack);
}

static void binding_paren_array(void)
{
    /* int (*p)[3]: p is a pointer to an array of 3 int. The ARRAY is
     * at paren depth 0 (applied first) and the POINTER at depth 1
     * (applied after), so the pointer is the outer shell. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t arr = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    const SC_Type *record = NULL;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 3u, SC_TYPE_QUAL_NONE,
                 &arr);
    expect_pointer(types, arr, SC_TYPE_QUAL_NONE, &expected);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_rparen(stack);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 5u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    record = sc_type_get(types, type_id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(record->base_type, arr);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, arr), 3u);
    decl_destroy(in, types, stack);
}

static void binding_double_pointer(void)
{
    /* int **p */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t inner = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &inner);
    expect_pointer(types, inner, SC_TYPE_QUAL_NONE, &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void binding_array_2d(void)
{
    /* int a[3][4]: array of 3 arrays of 4 int. Suffix constructors
     * bind in reverse token order: the [4] applies first. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t inner = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    const SC_Type *record = NULL;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 4u, SC_TYPE_QUAL_NONE,
                 &inner);
    expect_array(types, inner, 3u, SC_TYPE_QUAL_NONE, &expected);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_array(stack, 4u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    record = sc_type_get(types, type_id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->size, 48u); /* 3 * 4 * 4 bytes */
    SC_TEST_ASSERT_EQ_U64(record->base_type, inner);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, type_id), 3u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, inner), 4u);
    decl_destroy(in, types, stack);
}

static void binding_array_3d(void)
{
    /* int a[3][4][5] */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t d5 = 0u;
    uint32_t d4 = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 5u, SC_TYPE_QUAL_NONE,
                 &d5);
    expect_array(types, d5, 4u, SC_TYPE_QUAL_NONE, &d4);
    expect_array(types, d4, 3u, SC_TYPE_QUAL_NONE, &expected);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_array(stack, 4u, SC_TYPE_QUAL_NONE);
    push_array(stack, 5u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 4u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, type_id), 3u);
    decl_destroy(in, types, stack);
}

static void binding_function_returning_pointer(void)
{
    /* int *f(void): f is a function returning pointer to int. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t ptr_int = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    uint32_t f = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "f", &f);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &ptr_int);
    expect_function(types, ptr_int, NULL, 0u, &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, f);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, f);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_function(types, type_id, ptr_int, NULL, 0u));
    decl_destroy(in, types, stack);
}

static void binding_pointer_to_function(void)
{
    /* int (*f)(void): f is a pointer to a function returning int. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t fn = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    uint32_t f = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "f", &f);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, NULL, 0u, &fn);
    expect_pointer(types, fn, SC_TYPE_QUAL_NONE, &expected);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, f);
    push_rparen(stack);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 5u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, f);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void binding_function_returning_fnptr(void)
{
    /* int (*(*f)(int))(char): f is a pointer to a function taking int
     * and returning a pointer to a function taking char returning
     * int. Depth layering: depth 0 is FUNCTION(char), depth 1 is
     * POINTER then FUNCTION(int), depth 2 is POINTER. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t params_int[1];
    uint32_t params_char[1];
    uint32_t fn_char = 0u;
    uint32_t ptr_fn_char = 0u;
    uint32_t fn_int = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    uint32_t f = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "f", &f);
    params_int[0] = (uint32_t)SC_TYPE_ID_INT;
    params_char[0] = (uint32_t)SC_TYPE_ID_CHAR;
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, params_char, 1u,
                    &fn_char);
    expect_pointer(types, fn_char, SC_TYPE_QUAL_NONE, &ptr_fn_char);
    expect_function(types, ptr_fn_char, params_int, 1u, &fn_int);
    expect_pointer(types, fn_int, SC_TYPE_QUAL_NONE, &expected);

    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, f);
    push_rparen(stack);
    push_function(stack, params_int, 1u);
    push_rparen(stack);
    push_function(stack, params_char, 1u);
    apply_ok(stack, 0u, 9u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, f);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_pointer(types, type_id, fn_int, SC_TYPE_QUAL_NONE));
    SC_TEST_ASSERT(shape_function(types, fn_int, ptr_fn_char, params_int,
                                  1u));
    decl_destroy(in, types, stack);
}

static void binding_array_of_fnptrs(void)
{
    /* int (*a[3])(void): a is an array of 3 pointers to functions
     * returning int. Depth 1 applies POINTER then ARRAY, so the
     * array of pointers is the outer shell. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t fn = 0u;
    uint32_t ptr_fn = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    uint32_t a = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "a", &a);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, NULL, 0u, &fn);
    expect_pointer(types, fn, SC_TYPE_QUAL_NONE, &ptr_fn);
    expect_array(types, ptr_fn, 3u, SC_TYPE_QUAL_NONE, &expected);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, a);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_rparen(stack);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 6u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, a);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_array(types, type_id, ptr_fn, 3u,
                               SC_TYPE_QUAL_NONE));
    decl_destroy(in, types, stack);
}

static void binding_paren_array_of_pointers(void)
{
    /* int *(a[3]): the parentheses only regroup, so the record is
     * exactly the int *p[3] record (canonicalization). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t via_plain = 0u;
    uint32_t via_paren = 0u;

    decl_create(&in, &types, &stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &via_plain, NULL);

    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_rparen(stack);
    apply_ok(stack, 3u, 8u, (uint32_t)SC_TYPE_ID_INT, &via_paren, NULL);
    SC_TEST_ASSERT_EQ_U64(via_plain, via_paren);
    decl_destroy(in, types, stack);
}

static void binding_array_of_ptr_to_array_of_fnptrs(void)
{
    /* int (*(*a[2])[3])(void): a is an array of 2 pointers to arrays
     * of 3 pointers to functions returning int. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t fn = 0u;
    uint32_t ptr_fn = 0u;
    uint32_t arr3 = 0u;
    uint32_t ptr_arr3 = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, NULL, 0u, &fn);
    expect_pointer(types, fn, SC_TYPE_QUAL_NONE, &ptr_fn);
    expect_array(types, ptr_fn, 3u, SC_TYPE_QUAL_NONE, &arr3);
    expect_pointer(types, arr3, SC_TYPE_QUAL_NONE, &ptr_arr3);
    expect_array(types, ptr_arr3, 2u, SC_TYPE_QUAL_NONE, &expected);

    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_array(stack, 2u, SC_TYPE_QUAL_NONE);
    push_rparen(stack);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_rparen(stack);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 10u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, type_id), 2u);
    decl_destroy(in, types, stack);
}

/* ---- paren nesting battery ---------------------------------------------- */

static void paren_ident_only(void)
{
    /* int (p): grouping markers around a lone identifier. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    push_lparen(stack);
    push_ident(stack, p);
    push_rparen(stack);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, p);
    SC_TEST_ASSERT_EQ_U64(type_id, (uint64_t)SC_TYPE_ID_INT);
    decl_destroy(in, types, stack);
}

static void paren_depth_five(void)
{
    /* int ((((*p)))): five grouping layers around the pointer. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    size_t i;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &expected);
    for (i = 0u; i < 5u; ++i) {
        push_lparen(stack);
    }
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    for (i = 0u; i < 5u; ++i) {
        push_rparen(stack);
    }
    apply_ok(stack, 0u, 12u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void paren_depth_sixtyfour(void)
{
    /* 64 grouping layers: the applier is iterative and linear in op
     * count (design 3.6), so deep nesting must neither recurse on
     * the host stack nor misbind. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    size_t i;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &expected);
    for (i = 0u; i < 64u; ++i) {
        push_lparen(stack);
    }
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    for (i = 0u; i < 64u; ++i) {
        push_rparen(stack);
    }
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 130u);
    apply_ok(stack, 0u, 130u, (uint32_t)SC_TYPE_ID_INT, &type_id,
             &name_id);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT_EQ_U64(name_id, 1u);
    decl_destroy(in, types, stack);
}

static void paren_triple_pointer_nest(void)
{
    /* int (*(*(*p))): three pointer layers at increasing depth bind
     * as int ***. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t l1 = 0u;
    uint32_t l2 = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &l1);
    expect_pointer(types, l1, SC_TYPE_QUAL_NONE, &l2);
    expect_pointer(types, l2, SC_TYPE_QUAL_NONE, &expected);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_rparen(stack);
    push_rparen(stack);
    push_rparen(stack);
    apply_ok(stack, 0u, 10u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void paren_pointer_to_pointer_function(void)
{
    /* int *(*f)(void): f is a pointer to a function returning pointer
     * to int; the prefix POINTER is at depth 0 and binds loosest. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t ptr_int = 0u;
    uint32_t fn = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_NONE,
                   &ptr_int);
    expect_function(types, ptr_int, NULL, 0u, &fn);
    expect_pointer(types, fn, SC_TYPE_QUAL_NONE, &expected);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    push_rparen(stack);
    push_function(stack, NULL, 0u);
    apply_ok(stack, 0u, 6u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

/* ---- range contract violations ------------------------------------------ */

static void paren_empty_rejected(void)
{
    /* `int ()` is a C23 syntax error (GCC: expected identifier before
     * ')'), so a lone marker pair is SC_DECL_E_SYNTAX. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_lparen(stack);
    push_rparen(stack);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void paren_unbalanced_open(void)
{
    /* `int (*p` without the closing paren. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, 1u);
    apply_fail(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void paren_unbalanced_close(void)
{
    /* A closing marker with no opener inside the range. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_rparen(stack);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void two_ident_ops_rejected(void)
{
    /* A range with two IDENT ops is a caller bug (the parser scans
     * one declarator per range). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_ident(stack, 2u);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void empty_range_rejected(void)
{
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    apply_fail(stack, 1u, 1u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void inverted_range_rejected(void)
{
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 2u, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 2u, 1u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void range_above_count_rejected(void)
{
    /* A hi above the live op count is an unbalanced range. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    apply_fail(stack, 0u, 5u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void unknown_op_kind_rejected(void)
{
    /* Push accepts the op (push is a copy); the applier rejects an
     * unknown kind bit pattern with SC_DECL_E_SYNTAX per the
     * taxonomy. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_bogus_kind(stack);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, SC_DECL_E_SYNTAX);
    decl_destroy(in, types, stack);
}

static void unknown_base_type_id_resource(void)
{
    /* The base type id must already exist. An unknown id is a type
     * table rejection, which the taxonomy classifies as
     * SC_DECL_E_RESOURCE (SC_OK input, table says no). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t bogus = 0u;

    decl_create(&in, &types, &stack);
    bogus = (uint32_t)sc_type_table_count(types) + 100u;
    push_ident(stack, 1u);
    apply_fail(stack, 0u, 1u, bogus, SC_DECL_E_RESOURCE);
    decl_destroy(in, types, stack);
}

static void resource_array_size_overflow(void)
{
    /* 0x40000000 int elements multiply past UINT32_MAX; the type
     * table rejects with SC_OVERFLOW and the applier reports
     * SC_DECL_E_RESOURCE without truncating the count. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 0x40000000u, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_RESOURCE);
    decl_destroy(in, types, stack);
}

/* ---- constraint taxonomy ------------------------------------------------ */

static void return_array_base_rejected(void)
{
    /* `typedef int A[3]; A f(void);` is a function returning an array
     * (GCC: same error text). The base is the array record and the
     * FUNCTION op is the suffix. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t arr = 0u;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 3u, SC_TYPE_QUAL_NONE,
                 &arr);
    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    apply_fail(stack, 0u, 2u, arr, SC_DECL_E_RETURN_ARRAY);
    decl_destroy(in, types, stack);
}

static void return_array_suffix_rejected(void)
{
    /* `int f(void)[3]`: suffix constructors apply in reverse token
     * order, so the ARRAY wraps int first and the FUNCTION would
     * return it; C23 6.7.7 rejects a function returning an array. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_RETURN_ARRAY);
    decl_destroy(in, types, stack);
}

static void return_function_base_rejected(void)
{
    /* A function type as the base of another function declarator. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t fn = 0u;

    decl_create(&in, &types, &stack);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, NULL, 0u, &fn);
    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    apply_fail(stack, 0u, 2u, fn, SC_DECL_E_RETURN_FUNCTION);
    decl_destroy(in, types, stack);
}

static void return_function_suffix_rejected(void)
{
    /* `int f(void)(void)`: the second FUNCTION op would return the
     * first function type. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_function(stack, NULL, 0u);
    push_function(stack, NULL, 0u);
    apply_fail(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_RETURN_FUNCTION);
    decl_destroy(in, types, stack);
}

static void array_of_functions_rejected(void)
{
    /* `int f[3](void)`: the FUNCTION suffix applies first (reverse
     * token order) and the ARRAY would hold functions; C23 6.7.7
     * rejects an array of function type (GCC: declaration of 'f' as
     * array of functions). */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_function(stack, NULL, 0u);
    apply_fail(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_ARRAY_OF_FUNCTION);
    decl_destroy(in, types, stack);
}

static void array_of_incomplete_void_rejected(void)
{
    /* `void p[3]`: a sized array of the incomplete void builtin. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_VOID,
               SC_DECL_E_ARRAY_ELEMENT);
    decl_destroy(in, types, stack);
}

static void array_of_incomplete_tag_rejected(void)
{
    /* `struct tag p[3]`: a sized array of an incomplete tag record. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t tag = 0u;

    decl_create(&in, &types, &stack);
    expect_tag(types, SC_TYPE_STRUCT, &tag);
    SC_TEST_ASSERT(!sc_type_is_complete(types, tag));
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 0u, 2u, tag, SC_DECL_E_ARRAY_ELEMENT);
    decl_destroy(in, types, stack);
}

static void array_of_incomplete_array_rejected(void)
{
    /* `int p[3][]`: the inner incomplete array applies first and the
     * sized outer array would hold incomplete elements. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    push_array(stack, SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE);
    apply_fail(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_ARRAY_ELEMENT);
    decl_destroy(in, types, stack);
}

static void incomplete_array_of_complete_ok(void)
{
    /* `int p[][3]`: the incomplete bound is the outer array and the
     * elements are complete, so the form is accepted. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t inner = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_array(types, (uint32_t)SC_TYPE_ID_INT, 3u, SC_TYPE_QUAL_NONE,
                 &inner);
    expect_array(types, inner, SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE,
                 &expected);
    push_ident(stack, 1u);
    push_array(stack, SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE);
    push_array(stack, 3u, SC_TYPE_QUAL_NONE);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(!sc_type_is_complete(types, type_id));
    decl_destroy(in, types, stack);
}

static void qual_restrict_on_array_rejected(void)
{
    /* Qualifiers on an ARRAY op qualify the element type (C23 6.7.3),
     * so restrict bits land on the int element, and restrict on a non
     * pointer is SC_DECL_E_QUAL_RESTRICT. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_RESTRICT);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_QUAL_RESTRICT);
    decl_destroy(in, types, stack);
}

static void qual_restrict_pointer_ok(void)
{
    /* `int * restrict p`: restrict on a pointer is valid C23 and is
     * recorded on the pointer record. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    push_pointer(stack, SC_TYPE_QUAL_RESTRICT);
    push_ident(stack, 1u);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT(shape_pointer(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_RESTRICT));
    decl_destroy(in, types, stack);
}

static void qual_func_restrict_rejected(void)
{
    /* restrict on a function type is the qualifier combination C23
     * still forbids (GCC -std=c23: error: invalid use of 'restrict');
     * const and volatile on function types became legal in C23, so
     * restrict is the encoded SC_DECL_E_QUAL_FUNC case. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    push_function_qualified(stack, NULL, 0u, SC_TYPE_QUAL_RESTRICT);
    apply_fail(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT,
               SC_DECL_E_QUAL_FUNC);
    decl_destroy(in, types, stack);
}

static void qual_array_qualifies_element(void)
{
    /* `int p[3]` with const on the ARRAY op: the element type is so
     * qualified, not the array type (C23 6.7.3), so the array record
     * carries no qualifier bits and its base is the const int row. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t const_int = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;

    decl_create(&in, &types, &stack);
    expect_qualified(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_CONST,
                     &const_int);
    expect_array(types, const_int, 3u, SC_TYPE_QUAL_NONE, &expected);
    push_ident(stack, 1u);
    push_array(stack, 3u, SC_TYPE_QUAL_CONST);
    apply_ok(stack, 0u, 2u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_array(types, type_id, const_int, 3u,
                               SC_TYPE_QUAL_NONE));
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, const_int),
                          SC_TYPE_QUAL_CONST);
    decl_destroy(in, types, stack);
}

static void qual_const_volatile_chain(void)
{
    /* int *const *volatile p: the inner pointer is const qualified
     * and the outer pointer is volatile qualified; the applier
     * applies pointer ops in token order, so each level carries
     * exactly its own bits. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t inner = 0u;
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    const SC_Type *outer = NULL;

    decl_create(&in, &types, &stack);
    expect_pointer(types, (uint32_t)SC_TYPE_ID_INT, SC_TYPE_QUAL_CONST,
                   &inner);
    expect_pointer(types, inner, SC_TYPE_QUAL_VOLATILE, &expected);
    push_pointer(stack, SC_TYPE_QUAL_CONST);
    push_pointer(stack, SC_TYPE_QUAL_VOLATILE);
    push_ident(stack, 1u);
    apply_ok(stack, 0u, 3u, (uint32_t)SC_TYPE_ID_INT, &type_id, NULL);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    outer = sc_type_get(types, type_id);
    SC_TEST_ASSERT(outer != NULL);
    SC_TEST_ASSERT_EQ_U64(outer->qualifiers, SC_TYPE_QUAL_VOLATILE);
    SC_TEST_ASSERT_EQ_U64(outer->base_type, inner);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, inner),
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(types, inner)->base_type,
                          (uint64_t)SC_TYPE_ID_INT);
    decl_destroy(in, types, stack);
}

/* ---- abort contract paths ----------------------------------------------- */

static void get_out_of_range_fatals(void)
{
    /* sc_decl_stack_get aborts the contract for an out of range
     * index; the codebase convention (src/interner.c spelling) is a
     * fatal diagnostic plus a defensive NULL, which the counting sink
     * observes while in range calls stay silent. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t before = test_diag_errors;

    decl_create(&in, &types, &stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT(test_diag_errors == before);
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_decl_stack_get(stack, 1u) == NULL);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_decl_stack_get(stack, 100u) == NULL);
    SC_TEST_ASSERT(test_diag_errors > before);
    /* the in range op is still readable */
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_decl_stack_get(stack, 0u) != NULL);
    SC_TEST_ASSERT(test_diag_errors == before);
    decl_destroy(in, types, stack);
}

static void apply_null_out_type_fatals(void)
{
    /* NULL out_type_id is a contract violation; the defensive path
     * emits a fatal diagnostic and fails the apply without
     * constructing anything. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t before = test_diag_errors;
    SC_DeclStatus status;

    decl_create(&in, &types, &stack);
    push_ident(stack, 1u);
    before = test_diag_errors;
    status = sc_declarator_apply(stack, 0u, 1u, (uint32_t)SC_TYPE_ID_INT,
                                 NULL, NULL);
    SC_TEST_ASSERT(status != SC_DECL_OK);
    SC_TEST_ASSERT(test_diag_errors > before);
    decl_destroy(in, types, stack);
}

/* ---- watermark protocol (nested parameter ranges) ------------------------ */

static void rewind_invalid_arguments(void)
{
    /* rewind to the current count is a valid no operation; a mark
     * above the count and a NULL stack are SC_INVALID_ARGUMENT, and
     * the ops below a valid mark survive untouched. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t p = 0u;

    decl_create(&in, &types, &stack);
    intern_name(in, "p", &p);
    SC_TEST_ASSERT(sc_decl_stack_rewind(NULL, 0u) == SC_INVALID_ARGUMENT);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p);
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, 3u) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 2u);
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, 2u) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 2u);
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, 1u) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_get(stack, 0u)->kind,
                          SC_DECL_OP_POINTER);
    decl_destroy(in, types, stack);
}

static void handle_reflects_liveness(void)
{
    /* The M4 handle accessor mirrors the source manager live handle
     * pattern: the created stack while live, NULL once released. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;

    decl_create(&in, &types, &stack);
    SC_TEST_ASSERT(sc_decl_stack_singleton() == stack);
    decl_destroy(in, types, stack);
    SC_TEST_ASSERT(sc_decl_stack_singleton() == NULL);
}

static void watermark_single_param(void)
{
    /* int f(int *p): the parser pushes the outer ops below a mark,
     * applies the nested parameter range above it, rewinds to the
     * mark, pushes the FUNCTION op, and applies the whole range. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t f = 0u;
    uint32_t p = 0u;
    uint32_t param_type = 0u;
    uint32_t param_name = 1u;
    uint32_t params[1];
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    size_t mark;

    decl_create(&in, &types, &stack);
    intern_name(in, "f", &f);
    intern_name(in, "p", &p);

    push_ident(stack, f); /* outer sequence: just the name */
    mark = sc_decl_stack_count(stack);
    SC_TEST_ASSERT_EQ_U64(mark, 1u);

    /* nested parameter declarator `int *p` above the mark */
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p);
    apply_ok(stack, mark, sc_decl_stack_count(stack),
             (uint32_t)SC_TYPE_ID_INT, &param_type, &param_name);
    SC_TEST_ASSERT_EQ_U64(param_name, p);
    SC_TEST_ASSERT(shape_pointer(types, param_type, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_QUAL_NONE));

    /* rewind to the mark, then push the FUNCTION op carrying the
     * parameter type ids */
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, mark) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_decl_stack_count(stack), mark);
    params[0] = param_type;
    push_function(stack, params, 1u);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, params, 1u, &expected);
    apply_ok(stack, 0u, sc_decl_stack_count(stack),
             (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, f);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

static void watermark_two_params(void)
{
    /* int f(int (*fp)(void), char c): two nested parameter ranges,
     * each applied above the mark and rewound before the FUNCTION op
     * is pushed. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t f = 0u;
    uint32_t p1 = 0u;
    uint32_t p2 = 0u;
    uint32_t fn_void = 0u;
    uint32_t ptr_fn = 0u;
    uint32_t params[2];
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    size_t mark;

    decl_create(&in, &types, &stack);
    intern_name(in, "f", &f);
    intern_name(in, "fp", &p1);
    intern_name(in, "c", &p2);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, NULL, 0u, &fn_void);
    expect_pointer(types, fn_void, SC_TYPE_QUAL_NONE, &ptr_fn);
    params[0] = ptr_fn;
    params[1] = (uint32_t)SC_TYPE_ID_CHAR;
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, params, 2u, &expected);

    push_ident(stack, f);
    mark = sc_decl_stack_count(stack);

    /* first parameter: int (*fp)(void) */
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, p1);
    push_rparen(stack);
    push_function(stack, NULL, 0u);
    {
        uint32_t param_type = 0u;
        apply_ok(stack, mark, sc_decl_stack_count(stack),
                 (uint32_t)SC_TYPE_ID_INT, &param_type, NULL);
        SC_TEST_ASSERT_EQ_U64(param_type, ptr_fn);
    }
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, mark) == SC_OK);

    /* second parameter: char c */
    push_ident(stack, p2);
    {
        uint32_t param_type = 0u;
        apply_ok(stack, mark, sc_decl_stack_count(stack),
                 (uint32_t)SC_TYPE_ID_CHAR, &param_type, NULL);
        SC_TEST_ASSERT_EQ_U64(param_type, (uint64_t)SC_TYPE_ID_CHAR);
    }
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, mark) == SC_OK);

    push_function(stack, params, 2u);
    apply_ok(stack, 0u, sc_decl_stack_count(stack),
             (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, f);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    SC_TEST_ASSERT(shape_function(types, type_id, (uint32_t)SC_TYPE_ID_INT,
                                  params, 2u));
    decl_destroy(in, types, stack);
}

static void watermark_nested_composite(void)
{
    /* int (*g(int (*cb)(int)))(char): the outer declarator itself has
     * prefix ops below the mark, the parameter range nests above it,
     * and the final FUNCTION suffix lands above the closing marker.
     * Expected type: g is a function taking a pointer to a function
     * taking int returning int, and returning a pointer to a function
     * taking char returning int. */
    SC_Interner *in = NULL;
    SC_TypeTable *types = NULL;
    SC_DeclStack *stack = NULL;
    uint32_t g = 0u;
    uint32_t cb = 0u;
    uint32_t params_int[1];
    uint32_t params_char[1];
    uint32_t cb_fn = 0u;
    uint32_t cb_ptr = 0u;
    uint32_t fn_char = 0u;
    uint32_t ptr_fn_char = 0u;
    uint32_t outer_params[1];
    uint32_t expected = 0u;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    size_t mark;

    decl_create(&in, &types, &stack);
    intern_name(in, "g", &g);
    intern_name(in, "cb", &cb);
    params_int[0] = (uint32_t)SC_TYPE_ID_INT;
    params_char[0] = (uint32_t)SC_TYPE_ID_CHAR;
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, params_int, 1u,
                    &cb_fn);
    expect_pointer(types, cb_fn, SC_TYPE_QUAL_NONE, &cb_ptr);
    expect_function(types, (uint32_t)SC_TYPE_ID_INT, params_char, 1u,
                    &fn_char);
    expect_pointer(types, fn_char, SC_TYPE_QUAL_NONE, &ptr_fn_char);
    outer_params[0] = cb_ptr;
    expect_function(types, ptr_fn_char, outer_params, 1u, &expected);

    /* outer prefix: ( * g */
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, g);
    mark = sc_decl_stack_count(stack);

    /* nested parameter: int (*cb)(int) */
    push_lparen(stack);
    push_pointer(stack, SC_TYPE_QUAL_NONE);
    push_ident(stack, cb);
    push_rparen(stack);
    push_function(stack, params_int, 1u);
    {
        uint32_t param_type = 0u;
        apply_ok(stack, mark, sc_decl_stack_count(stack),
                 (uint32_t)SC_TYPE_ID_INT, &param_type, NULL);
        SC_TEST_ASSERT_EQ_U64(param_type, cb_ptr);
    }
    SC_TEST_ASSERT(sc_decl_stack_rewind(stack, mark) == SC_OK);

    /* outer suffix: FUNCTION(params) ) (char) */
    push_function(stack, outer_params, 1u);
    push_rparen(stack);
    push_function(stack, params_char, 1u);
    apply_ok(stack, 0u, sc_decl_stack_count(stack),
             (uint32_t)SC_TYPE_ID_INT, &type_id, &name_id);
    SC_TEST_ASSERT_EQ_U64(name_id, g);
    SC_TEST_ASSERT_EQ_U64(type_id, expected);
    decl_destroy(in, types, stack);
}

/* ---- suite ---------------------------------------------------------------- */

const SC_Test sc_declarator_test_table[] = {
    { "decl/suite_setup", decl_suite_setup },
    { "decl/create_destroy_recreate", create_destroy_recreate },
    { "decl/second_create_rejected", second_create_rejected },
    { "decl/destroy_null_noop", destroy_null_noop },
    { "decl/reset_empties_and_reuses", reset_empties_and_reuses },
    { "decl/push_get_round_trip", push_get_round_trip },
    { "decl/push_null_rejected", push_null_rejected },
    { "decl/reset_null_rejected", reset_null_rejected },
    { "decl/rewind_invalid_arguments", rewind_invalid_arguments },
    { "decl/handle_reflects_liveness", handle_reflects_liveness },
    { "decl/op_pointer_alone", op_pointer_alone },
    { "decl/op_pointer_named", op_pointer_named },
    { "decl/op_pointer_const", op_pointer_const },
    { "decl/op_pointer_volatile", op_pointer_volatile },
    { "decl/op_pointer_const_volatile", op_pointer_const_volatile },
    { "decl/op_pointer_to_qualified_pointee",
      op_pointer_to_qualified_pointee },
    { "decl/op_array_sized", op_array_sized },
    { "decl/op_array_incomplete", op_array_incomplete },
    { "decl/op_array_zero_length", op_array_zero_length },
    { "decl/op_function_zero_params", op_function_zero_params },
    { "decl/op_function_void_normalized", op_function_void_normalized },
    { "decl/op_function_n_params", op_function_n_params },
    { "decl/op_function_abstract", op_function_abstract },
    { "decl/op_ident_alone", op_ident_alone },
    { "decl/op_ident_out_name_null", op_ident_out_name_null },
    { "decl/op_abstract_name_zero", op_abstract_name_zero },
    { "decl/binding_int_pointer", binding_int_pointer },
    { "decl/binding_pointer_array", binding_pointer_array },
    { "decl/binding_paren_array", binding_paren_array },
    { "decl/binding_double_pointer", binding_double_pointer },
    { "decl/binding_array_2d", binding_array_2d },
    { "decl/binding_array_3d", binding_array_3d },
    { "decl/binding_function_returning_pointer",
      binding_function_returning_pointer },
    { "decl/binding_pointer_to_function", binding_pointer_to_function },
    { "decl/binding_function_returning_fnptr",
      binding_function_returning_fnptr },
    { "decl/binding_array_of_fnptrs", binding_array_of_fnptrs },
    { "decl/binding_paren_array_of_pointers",
      binding_paren_array_of_pointers },
    { "decl/binding_array_of_ptr_to_array_of_fnptrs",
      binding_array_of_ptr_to_array_of_fnptrs },
    { "decl/paren_ident_only", paren_ident_only },
    { "decl/paren_depth_five", paren_depth_five },
    { "decl/paren_depth_sixtyfour", paren_depth_sixtyfour },
    { "decl/paren_triple_pointer_nest", paren_triple_pointer_nest },
    { "decl/paren_pointer_to_pointer_function",
      paren_pointer_to_pointer_function },
    { "decl/paren_empty_rejected", paren_empty_rejected },
    { "decl/paren_unbalanced_open", paren_unbalanced_open },
    { "decl/paren_unbalanced_close", paren_unbalanced_close },
    { "decl/two_ident_ops_rejected", two_ident_ops_rejected },
    { "decl/empty_range_rejected", empty_range_rejected },
    { "decl/inverted_range_rejected", inverted_range_rejected },
    { "decl/range_above_count_rejected", range_above_count_rejected },
    { "decl/unknown_op_kind_rejected", unknown_op_kind_rejected },
    { "decl/unknown_base_type_id_resource", unknown_base_type_id_resource },
    { "decl/resource_array_size_overflow", resource_array_size_overflow },
    { "decl/return_array_base_rejected", return_array_base_rejected },
    { "decl/return_array_suffix_rejected", return_array_suffix_rejected },
    { "decl/return_function_base_rejected",
      return_function_base_rejected },
    { "decl/return_function_suffix_rejected",
      return_function_suffix_rejected },
    { "decl/array_of_functions_rejected", array_of_functions_rejected },
    { "decl/array_of_incomplete_void_rejected",
      array_of_incomplete_void_rejected },
    { "decl/array_of_incomplete_tag_rejected",
      array_of_incomplete_tag_rejected },
    { "decl/array_of_incomplete_array_rejected",
      array_of_incomplete_array_rejected },
    { "decl/incomplete_array_of_complete_ok",
      incomplete_array_of_complete_ok },
    { "decl/qual_restrict_on_array_rejected",
      qual_restrict_on_array_rejected },
    { "decl/qual_restrict_pointer_ok", qual_restrict_pointer_ok },
    { "decl/qual_func_restrict_rejected", qual_func_restrict_rejected },
    { "decl/qual_array_qualifies_element", qual_array_qualifies_element },
    { "decl/qual_const_volatile_chain", qual_const_volatile_chain },
    { "decl/get_out_of_range_fatals", get_out_of_range_fatals },
    { "decl/apply_null_out_type_fatals", apply_null_out_type_fatals },
    { "decl/watermark_single_param", watermark_single_param },
    { "decl/watermark_two_params", watermark_two_params },
    { "decl/watermark_nested_composite", watermark_nested_composite },
};

const size_t sc_declarator_test_table_count =
    sizeof(sc_declarator_test_table) / sizeof(sc_declarator_test_table[0]);
