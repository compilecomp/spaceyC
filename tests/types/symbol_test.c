#include "symbol.h"
#include "scstd/diagnostic.h"
#include "test_harness.h"

#include <stddef.h>
/*
 * Symbol table tests (src/symbol.h contract; design sections 3.2,
 * 3.5, and 4.8). Exhaustive unit coverage for the frozen binding
 * contract: singleton lifecycle, file scope identity, scope push and
 * pop of every kind, the insertion status taxonomy, shadowing and
 * rollback across nesting levels, namespace independence, watermark
 * rewind with dead capacity reuse, tombstone behavior, rehash growth
 * with the undo log intact, and the documented abort paths.
 *
 * Every test creates a fresh table first and destroys it at the end
 * (the singleton resets between tests, so each test is self
 * contained). No heap, no stdio: the counting diagnostic sink is the
 * only side channel and exists for the abort paths of sc_symbol_get,
 * sc_symbol_scope_parent, and sc_symbol_scope_kind, exactly like
 * tests/preprocessor/interner_test.c tests sc_interner_spelling.
 *
 * Growth facts documented by src/symbol.c: the table starts with 16
 * buckets at a 3/4 load factor over occupied cells (live bindings
 * plus tombstones), so the first rehash runs when the 12th distinct
 * key is bound and the later ones when the 24th, 48th, and 96th
 * occupied cells appear. The record, undo, and scope arrays start at
 * 16, 16, and 8 entries with checked doubling. The stress tests bind
 * 128 distinct keys in one scope (four rehashes to 256 buckets) and
 * 80 keys split over two scopes (three rehashes), then verify the
 * rollbacks and every surviving binding.
 */

static uint32_t test_diag_errors;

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

static void symbol_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

/* ---- singleton lifecycle ---------------------------------------------- */

static void file_scope_is_scope_zero(void)
{
    /* create pushes the file scope: it is scope 0, kind FILE, parent
     * NONE, and the current scope of a fresh table. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, 0u) == SC_SCOPE_FILE);
    SC_TEST_ASSERT(sc_symbol_scope_parent(t, 0u) == SC_SCOPE_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    sc_symbol_table_destroy(t);
}

static void create_destroy_recreate(void)
{
    /* destroy returns the singleton to a clean state, so a create
     * after it starts from the file scope again. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    5u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    sc_symbol_table_destroy(t);

    t = sc_symbol_table_create();
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    sc_symbol_table_destroy(t);
}

static void second_create_rejected(void)
{
    /* Only one table may be live: a second create returns NULL and
     * the live table keeps working; after destroy a create succeeds. */
    SC_SymbolTable *first = sc_symbol_table_create();
    SC_SymbolTable *second;
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(first != NULL);
    second = sc_symbol_table_create();
    SC_TEST_ASSERT(second == NULL);
    SC_TEST_ASSERT(sc_symbol_insert(first, SC_NS_ORDINARY, 1u,
                                    SC_SYMBOL_OBJECT, 2u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(first), 1u);
    sc_symbol_table_destroy(first);

    second = sc_symbol_table_create();
    SC_TEST_ASSERT(second != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(second), 1u);
    sc_symbol_table_destroy(second);
}

static void destroy_null_and_dead_table(void)
{
    /* destroy of a NULL table with no live singleton is the
     * documented no operation, a second destroy of a dead table is
     * safe, and the table can be created again afterwards. The NULL
     * handle clause is asserted in this dead state only: the
     * delivered singleton releases the live table when the handle is
     * NULL, which this suite reports as a contract concern rather
     * than asserting either behavior of the live state. */
    SC_SymbolTable *t;

    sc_symbol_table_destroy(NULL);
    t = sc_symbol_table_create();
    SC_TEST_ASSERT(t != NULL);
    sc_symbol_table_destroy(t);
    sc_symbol_table_destroy(t);
    t = sc_symbol_table_create();
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    sc_symbol_table_destroy(t);
}

/* ---- scope stack ------------------------------------------------------ */

static void scope_push_every_kind(void)
{
    /* FUNCTION, BLOCK, and PROTOTYPE scopes push and pop in stack
     * order; each record carries its kind and parent; the current
     * scope tracks the top. */
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t function_scope = 0u;
    uint32_t block_scope = 0u;
    uint32_t prototype_scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_FUNCTION,
                                        &function_scope) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(function_scope, 1u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, function_scope) ==
                   SC_SCOPE_FUNCTION);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, function_scope), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), function_scope);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &block_scope) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(block_scope, 2u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, block_scope) == SC_SCOPE_BLOCK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, block_scope),
                          function_scope);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_PROTOTYPE,
                                        &prototype_scope) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(prototype_scope, 3u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, prototype_scope) ==
                   SC_SCOPE_PROTOTYPE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, prototype_scope),
                          block_scope);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 4u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), block_scope);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), function_scope);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    sc_symbol_table_destroy(t);
}

static void scope_push_invalid_arguments(void)
{
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t scope = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    /* the file scope exists exactly once: pushing it again fails */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_FILE, &scope) ==
                   SC_INVALID_ARGUMENT);
    /* kinds outside the frozen enumeration */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, (SC_ScopeKind)7, &scope) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, (SC_ScopeKind)99, &scope) ==
                   SC_INVALID_ARGUMENT);
    /* null handles */
    SC_TEST_ASSERT(sc_symbol_scope_push(NULL, SC_SCOPE_BLOCK, &scope) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, NULL) ==
                   SC_INVALID_ARGUMENT);
    /* no rejection above disturbed the stack or diagnosed */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    sc_symbol_table_destroy(t);
}

static void pop_file_scope_rejected(void)
{
    /* Popping the file scope is rejected; the table is unchanged. */
    SC_SymbolTable *t = sc_symbol_table_create();

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    sc_symbol_table_destroy(t);
}

static void pop_out_of_order_rejected(void)
{
    /* The pop interface has no scope id operand: pop always removes
     * the stack top, so a scope with a scope pushed on top of it can
     * never be popped first. The rollback proves the order: only the
     * bindings of the top scope leave, the outer ones stay. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t outer = 0u;
    uint32_t inner = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &outer) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    10u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &inner) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    20u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 1u);

    /* the pop removed the inner scope, never the outer under it */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), outer);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    sc_symbol_table_destroy(t);
}

static void pop_null_table_rejected(void)
{
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_scope_pop(NULL) == SC_INVALID_ARGUMENT);
    /* the rejection did not disturb the live stack */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 2u);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    sc_symbol_table_destroy(t);
}

static void scope_stack_growth(void)
{
    /* The scope record array starts at 8 entries (src/symbol.c), so
     * 24 pushes force two checked doublings; every scope keeps its
     * kind and parent afterwards and the pops unwind the stack. */
    static const SC_ScopeKind kinds[24] = {
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
        SC_SCOPE_BLOCK,    SC_SCOPE_FUNCTION, SC_SCOPE_PROTOTYPE,
    };
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t ids[24];
    uint32_t i;

    SC_TEST_ASSERT(t != NULL);
    for (i = 0u; i < 24u; ++i) {
        SC_TEST_ASSERT(sc_symbol_scope_push(t, kinds[i], &ids[i]) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(ids[i], (uint64_t)i + 1u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), (uint64_t)i + 2u);
    }
    for (i = 0u; i < 24u; ++i) {
        uint32_t expected_parent = (i == 0u) ? 0u : ids[i - 1u];

        SC_TEST_ASSERT(sc_symbol_scope_kind(t, ids[i]) == kinds[i]);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, ids[i]),
                               expected_parent);
    }
    for (i = 0u; i < 24u; ++i) {
        SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    sc_symbol_table_destroy(t);
}

static void scope_id_slot_reuse_after_pop(void)
{
    /* Scope ids are stack slots: a popped id is out of range at once
     * (the accessors abort) and the next push reuses the slot. */
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t first = 0u;
    uint32_t second = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &first) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(first, 1u);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);

    /* the popped id is out of range immediately: the abort paths */
    SC_TEST_ASSERT(sc_symbol_scope_parent(t, first) == SC_SCOPE_NONE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, first) == SC_SCOPE_FILE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;

    /* the next push recycles the stack slot */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_PROTOTYPE, &second) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(second, 1u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, second) == SC_SCOPE_PROTOTYPE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, second), 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    sc_symbol_table_destroy(t);
}

/* ---- insert and lookup ------------------------------------------------ */

static void insert_and_lookup_ordinary(void)
{
    /* A fresh ordinary binding: INSERTED, index 0, every record field
     * round trips, and a different name stays unbound. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint16_t flags = (uint16_t)(SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                                 SC_SYMBOL_FLAG_DEFINED);
    const SC_Symbol *record;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 7u,
                                    SC_SYMBOL_FUNCTION, 42u, flags, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 7u), index);

    record = sc_symbol_get(t, index);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->name_id, 7u);
    SC_TEST_ASSERT_EQ_U64(record->type_id, 42u);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_FUNCTION);
    SC_TEST_ASSERT_EQ_U64(record->flags, flags);
    /* the frame allocator writes this at M6; M5 leaves it 0 */
    SC_TEST_ASSERT_EQ_U64(record->stack_offset, 0);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 8u) ==
                   SC_SYMBOL_INDEX_NONE);
    sc_symbol_table_destroy(t);
}

static void insert_name_zero_rejected(void)
{
    /* name id 0 is the interner "not interned" sentinel: rejected. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 0u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 0u) ==
                   SC_SYMBOL_INDEX_NONE);
    sc_symbol_table_destroy(t);
}

static void insert_null_arguments_and_dead_table(void)
{
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(NULL, SC_NS_ORDINARY, 1u,
                                    SC_SYMBOL_OBJECT, 1u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, NULL,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    NULL) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    sc_symbol_table_destroy(t);
    /* a dead singleton rejects every insert */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
}

static void insert_reserved_kinds_rejected(void)
{
    /* MEMBER and LABEL bindings wait for their M8 and M6 containers
     * and are rejected honestly; values past the enumeration too. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_MEMBER,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_LABEL,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u,
                                    (SC_SymbolKind)9, 1u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    sc_symbol_table_destroy(t);
}

static void insert_reserved_namespaces_rejected(void)
{
    /* The LABEL and MEMBER key spaces wait for M6 and M8; lookups in
     * them hold no bindings by construction. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_LABEL, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_MEMBER, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(t, (SC_SymNamespace)9, 1u,
                                    SC_SYMBOL_OBJECT, 1u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_LABEL, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_MEMBER, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    sc_symbol_table_destroy(t);
}

static void enumerator_binding(void)
{
    /* Enumerators bind in the ordinary namespace with the ENUMERATOR
     * kind; the flags ride along verbatim. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint16_t flags = (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                                 SC_SYMBOL_FLAG_DEFINED);
    const SC_Symbol *record;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 5u,
                                    SC_SYMBOL_ENUMERATOR, 4u, flags, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 5u), index);

    record = sc_symbol_get(t, index);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_ENUMERATOR);
    SC_TEST_ASSERT_EQ_U64(record->type_id, 4u);
    SC_TEST_ASSERT_EQ_U64(record->flags, flags);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    sc_symbol_table_destroy(t);
}

static void flags_round_trip(void)
{
    /* Every documented flag bit, alone and combined, stores and
     * returns verbatim (the parser owns the semantics). */
    static const uint16_t flag_rows[7] = {
        SC_SYMBOL_FLAG_NONE,
        SC_SYMBOL_FLAG_STATIC_STORAGE,
        SC_SYMBOL_FLAG_EXTERNAL_LINKAGE,
        SC_SYMBOL_FLAG_INTERNAL_LINKAGE,
        SC_SYMBOL_FLAG_DEFINED,
        SC_SYMBOL_FLAG_TENTATIVE,
        (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                   SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                   SC_SYMBOL_FLAG_INTERNAL_LINKAGE |
                   SC_SYMBOL_FLAG_DEFINED |
                   SC_SYMBOL_FLAG_TENTATIVE),
    };
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t i;

    SC_TEST_ASSERT(t != NULL);
    for (i = 0u; i < 7u; ++i) {
        const SC_Symbol *record;

        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, i + 1u,
                                        SC_SYMBOL_OBJECT, i, flag_rows[i],
                                        &status, &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, i);
        record = sc_symbol_get(t, index);
        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT_EQ_U64(record->flags, flag_rows[i]);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 7u);
    sc_symbol_table_destroy(t);
}

static void lookup_null_and_invalid_arguments(void)
{
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 3u, SC_SYMBOL_OBJECT,
                                    3u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    /* name id 0 is the not interned sentinel */
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 0u) ==
                   SC_SYMBOL_INDEX_NONE);
    /* namespaces outside the enumeration report unbound */
    SC_TEST_ASSERT(sc_symbol_lookup(t, (SC_SymNamespace)7, 3u) ==
                   SC_SYMBOL_INDEX_NONE);
    /* the live binding still resolves and nothing above diagnosed */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 3u), index);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    /* A dead table reports the sentinel for lookups and counts. The
     * NULL handle clause of the header is asserted in this dead
     * state only: the delivered singleton probes the live table when
     * the handle is NULL, which this suite reports as a contract
     * concern rather than asserting either behavior of the live
     * state. */
    sc_symbol_table_destroy(t);
    SC_TEST_ASSERT(sc_symbol_lookup(NULL, SC_NS_ORDINARY, 3u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 3u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT(sc_symbol_scope_current(NULL) == SC_SCOPE_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(NULL), 0u);
}

/* ---- insertion status taxonomy ---------------------------------------- */

static void same_scope_exists_returns_existing(void)
{
    /* A key bound in the current scope reports SAME_SCOPE_EXISTS
     * with the existing index; the record and the count are
     * unchanged, whatever kind, type, or flags the repeat carries. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t again = 0u;
    const SC_Symbol *record;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 4u, SC_SYMBOL_TYPEDEF,
                                    100u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 4u, SC_SYMBOL_OBJECT,
                                    200u, SC_SYMBOL_FLAG_STATIC_STORAGE,
                                    &status, &again) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(again, index);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);

    record = sc_symbol_get(t, index);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT_EQ_U64(record->type_id, 100u);
    SC_TEST_ASSERT_EQ_U64(record->flags, (uint64_t)SC_SYMBOL_FLAG_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 4u), index);
    sc_symbol_table_destroy(t);
}

static void same_scope_exists_after_shadow(void)
{
    /* The taxonomy compares the scope of the FOUND record: after a
     * shadowing insert the current scope holds the key, so the same
     * scope outcome reports the inner record, never the hidden outer
     * one. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t again = 0u;
    uint32_t scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    2u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 1u);

    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    3u, SC_SYMBOL_FLAG_NONE, &status,
                                    &again) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(again, 1u); /* the inner record */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);

    /* the pop restores the outer binding exactly */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    sc_symbol_table_destroy(t);
}

static void typedef_redeclaration_caller_decision(void)
{
    /* C23 permits redeclaring a typedef name in the same scope when
     * the type is the same. The table only reports the existing
     * record for both the identical and the conflicting repeat; the
     * parser decides legality. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t same_type = 0u;
    uint32_t other_type = 0u;
    uint32_t scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_TYPEDEF,
                                    50u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    /* identical redeclaration: the same type id */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_TYPEDEF,
                                    50u, SC_SYMBOL_FLAG_NONE, &status,
                                    &same_type) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(same_type, index);
    /* conflicting redeclaration: a different type id, still the
     * caller's decision; the table stays unchanged */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_TYPEDEF,
                                    51u, SC_SYMBOL_FLAG_NONE, &status,
                                    &other_type) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(other_type, index);
    {
        const SC_Symbol *record = sc_symbol_get(t, index);

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 50u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                   SC_SYMBOL_INDEX_NONE);
    sc_symbol_table_destroy(t);
}

static void same_scope_exists_across_rehash(void)
{
    /* Rebiding a key in the same scope after the table rehashed: the
     * probe must find the rehashed cell, so the same scope outcome
     * still reports the original index. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t again = 0u;
    uint32_t scope = 0u;
    uint32_t n;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    /* 20 distinct keys: the 12th crosses the 3/4 load factor of the
     * initial 16 buckets and forces the first rehash */
    for (n = 1u; n <= 20u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 7u, SC_SYMBOL_OBJECT,
                                    999u, SC_SYMBOL_FLAG_NONE, &status,
                                    &again) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(again, 6u); /* name 7 was index 6 */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 20u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 7u), 6u);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    sc_symbol_table_destroy(t);
}

/* ---- shadowing and rollback ------------------------------------------- */

static void shadowing_nested_restore_three_levels(void)
{
    /* Four nesting levels of the same name: every push shadows the
     * previous binding, every pop restores the exact previous
     * index and type. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t s1 = 0u;
    uint32_t s2 = 0u;
    uint32_t s3 = 0u;
    uint32_t found = 0u;
    const SC_Symbol *record;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &s1) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    2u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 1u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &s2) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    3u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 2u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_PROTOTYPE, &s3) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    4u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 3u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 4u);

    /* the innermost record is visible at the deepest level */
    found = sc_symbol_lookup(t, SC_NS_ORDINARY, 1u);
    SC_TEST_ASSERT_EQ_U64(found, 3u);
    record = sc_symbol_get(t, found);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->type_id, 4u);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, s3);

    /* each pop restores the previous binding exactly */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_get(t, 2u)->type_id, 3u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 3u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_get(t, 1u)->type_id, 2u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_get(t, 0u)->type_id, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(t), 0u);
    sc_symbol_table_destroy(t);
}

static void shadowed_typedef_vs_object_kinds(void)
{
    /* A typedef hidden by an object and an object hidden by a
     * typedef: the kinds and type ids swap per level and restore
     * exactly on pop, in both directions. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    /* direction one: typedef in the file scope, object inside */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_TYPEDEF,
                                    10u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    20u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 1u);
    {
        const SC_Symbol *record = sc_symbol_get(
            t, sc_symbol_lookup(t, SC_NS_ORDINARY, 1u));

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 20u);
    }
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    {
        const SC_Symbol *record = sc_symbol_get(
            t, sc_symbol_lookup(t, SC_NS_ORDINARY, 1u));

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 10u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 0u);

    /* direction two: object in the file scope, typedef inside. The
     * pop above rewound the array, so this binding takes the dead
     * slot 1 (dead capacity reuse). */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    11u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 1u);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_TYPEDEF,
                                    21u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    {
        const SC_Symbol *record = sc_symbol_get(
            t, sc_symbol_lookup(t, SC_NS_ORDINARY, 2u));

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 21u);
    }
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    {
        const SC_Symbol *record = sc_symbol_get(
            t, sc_symbol_lookup(t, SC_NS_ORDINARY, 2u));

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 11u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);
    sc_symbol_table_destroy(t);
}

static void tag_vs_ordinary_namespaces_independent(void)
{
    /* The ordinary and tag namespaces are independent key spaces for
     * the same name id: separate records, separate duplicates,
     * separate shadowing and restore. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 9u, SC_SYMBOL_TYPEDEF,
                                    30u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_TAG, 9u, SC_SYMBOL_TAG, 31u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
    SC_TEST_ASSERT_EQ_U64(index, 1u);

    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 9u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_TAG, 9u), 1u);
    SC_TEST_ASSERT(sc_symbol_get(t, 0u)->kind ==
                   (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT(sc_symbol_get(t, 1u)->kind == (uint16_t)SC_SYMBOL_TAG);

    /* same scope duplicates are per namespace */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 9u, SC_SYMBOL_TYPEDEF,
                                    32u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_TAG, 9u, SC_SYMBOL_TAG, 33u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
    SC_TEST_ASSERT_EQ_U64(index, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);

    /* shadowing one namespace leaves the other untouched */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 9u, SC_SYMBOL_OBJECT,
                                    34u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 2u);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_TAG, 9u, SC_SYMBOL_TAG, 35u,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
    SC_TEST_ASSERT_EQ_U64(index, 3u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 9u), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_TAG, 9u), 3u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 9u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_get(t, 0u)->type_id, 30u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_TAG, 9u), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_get(t, 1u)->type_id, 31u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);
    sc_symbol_table_destroy(t);
}

/* ---- watermark rewind and dead capacity ------------------------------- */

static void watermark_rewind_counts(void)
{
    /* The count is the symbol array watermark: a push freezes it, a
     * pop rewinds it; the file scope watermark is 0 and the popped
     * bindings look up as unbound. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t s1 = 0u;
    uint32_t s2 = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &s1) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u); /* watermark frozen */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u, SC_SYMBOL_OBJECT,
                                    2u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &s2) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 3u, SC_SYMBOL_OBJECT,
                                    3u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 3u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 3u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u), 1u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u) ==
                   SC_SYMBOL_INDEX_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    sc_symbol_table_destroy(t);
}

static void dead_capacity_reuse_after_pop(void)
{
    /* A pop rewinds the array, so a later scope reuses the dead
     * records: the reinserted bindings land on the same indices and
     * the lookups stay correct through repeated cycles. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t cycle = 0u;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 9u, SC_SYMBOL_OBJECT,
                                    9u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);

    for (cycle = 0u; cycle < 2u; ++cycle) {
        SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) ==
                       SC_OK);
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u,
                                        SC_SYMBOL_OBJECT, 1u,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, 1u); /* the dead slot again */
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u,
                                        SC_SYMBOL_OBJECT, 2u,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, 2u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 3u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u), 1u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u), 2u);

        SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                       SC_SYMBOL_INDEX_NONE);
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    /* the file scope binding survived every cycle */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 9u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    sc_symbol_table_destroy(t);
}

static void count_invariants_through_cycles(void)
{
    /* The record count and scope count stay exact through two full
     * push, insert, pop cycles. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t cycle = 0u;

    SC_TEST_ASSERT(t != NULL);
    for (cycle = 0u; cycle < 2u; ++cycle) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
        SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) ==
                       SC_OK);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 2u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u,
                                        SC_SYMBOL_OBJECT, 1u,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, 0u);
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 2u,
                                        SC_SYMBOL_OBJECT, 2u,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, 1u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 2u);
        SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 1u) ==
                       SC_SYMBOL_INDEX_NONE);
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, 2u) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    /* a file scope binding persists across the cycles */
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 3u, SC_SYMBOL_OBJECT,
                                    3u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, 3u), 0u);
    sc_symbol_table_destroy(t);
}

/* ---- growth stress: rollback across rehashes --------------------------- */

static void tombstone_reuse_after_pop(void)
{
    /* A pop writes tombstones for the bindings it removes (probe run
     * safety); rebinding the same keys reuses the dead cells, and a
     * later growth sweeps the tombstones while every binding stays
     * reachable. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t n;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    /* 14 keys: the 12th crosses the initial load factor, so the
     * scope already forces one rehash */
    for (n = 1u; n <= 14u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 14u);
    for (n = 1u; n <= 14u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 1u);
    }
    /* the pop leaves 14 tombstones behind */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    for (n = 1u; n <= 14u; ++n) {
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, n) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    /* rebinding the same keys reuses the dead cells (and the dead
     * record slots); enough new keys then force a growth that must
     * sweep the tombstones */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    for (n = 1u; n <= 28u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 28u);
    for (n = 1u; n <= 28u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 1u);
    }
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    for (n = 1u; n <= 28u; ++n) {
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, n) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    sc_symbol_table_destroy(t);
}

static void undo_across_rehash_growth(void)
{
    /* Rollback across forced rehashes: the scope binds 128 distinct
     * keys (120 fresh keys plus 8 shadows of file scope bindings),
     * driving four bucket doublings (16 to 256, the load factor
     * fires at the 12th, 24th, 48th, and 96th occupied cell) and
     * growth of the record and undo arrays. The undo entries were
     * recorded before the rehashes and must replay correctly after
     * them, because they probe by key, never by slot. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t n;

    SC_TEST_ASSERT(t != NULL);
    /* 8 file scope bindings survive the whole test */
    for (n = 1u; n <= 8u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 8u);

    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    /* 120 fresh keys: indices 8 to 127 */
    for (n = 101u; n <= 220u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 93u);
    }
    /* the 8 file scope names shadowed: indices 128 to 135 */
    for (n = 1u; n <= 8u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, 1000u + n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_SHADOWED);
        SC_TEST_ASSERT_EQ_U64(index, 127u + n);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 136u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 2u);

    /* every binding resolves while the table has rehashed several
     * times: the inner shadows and the 120 fresh keys */
    for (n = 1u; n <= 8u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              127u + n);
    }
    for (n = 101u; n <= 220u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 93u);
    }
    {
        const SC_Symbol *record = sc_symbol_get(
            t, sc_symbol_lookup(t, SC_NS_ORDINARY, 1u));

        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
        SC_TEST_ASSERT_EQ_U64(record->type_id, 1001u);
    }

    /* the pop rewinds 128 bindings across four rehashes */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(t), 1u);
    for (n = 101u; n <= 220u; ++n) {
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, n) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    /* the outer bindings restore to their exact original indices */
    for (n = 1u; n <= 8u; ++n) {
        uint32_t found = sc_symbol_lookup(t, SC_NS_ORDINARY, n);
        const SC_Symbol *record;

        SC_TEST_ASSERT_EQ_U64(found, n - 1u);
        record = sc_symbol_get(t, found);
        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT_EQ_U64(record->type_id, n);
        SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
        SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
    }
    sc_symbol_table_destroy(t);
}

static void probe_run_safety_after_pop(void)
{
    /* The tombstone invariant: a pop MUST NOT write an empty cell,
     * because a live binding placed further down the same probe run
     * would become unreachable. The lower scope binds 40 keys, the
     * upper scope 40 more, and a growth interleaves their cells; the
     * pop of the upper scope must leave every binding of the lower
     * scope reachable through the tombstone field. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t lower = 0u;
    uint32_t upper = 0u;
    uint32_t n;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &lower) == SC_OK);
    /* 40 keys: rehashes at the 12th and 24th occupied cell */
    for (n = 1u; n <= 40u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &upper) == SC_OK);
    /* 40 more keys: the third rehash fires near the 48th live cell */
    for (n = 41u; n <= 80u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 80u);
    for (n = 1u; n <= 80u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 1u);
    }
    /* the pop writes 40 tombstones; the surviving bindings MUST stay
     * reachable: this fails loudly if a restore empties a cell */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 40u);
    for (n = 1u; n <= 40u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 1u);
    }
    for (n = 41u; n <= 80u; ++n) {
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, n) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    /* tombstone reuse: the popped keys rebind in a fresh scope */
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &upper) == SC_OK);
    for (n = 41u; n <= 80u; ++n) {
        SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, n,
                                        SC_SYMBOL_OBJECT, n,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_INSERTED);
        SC_TEST_ASSERT_EQ_U64(index, n - 1u);
    }
    for (n = 1u; n <= 80u; ++n) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(t, SC_NS_ORDINARY, n),
                              n - 1u);
    }
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    for (n = 1u; n <= 80u; ++n) {
        SC_TEST_ASSERT(sc_symbol_lookup(t, SC_NS_ORDINARY, n) ==
                       SC_SYMBOL_INDEX_NONE);
    }
    sc_symbol_table_destroy(t);
}

/* ---- abort paths ------------------------------------------------------ */

static void scope_parent_invalid_id_fatals(void)
{
    /* Out of range scope ids abort the contract: a fatal diagnostic
     * plus the none sentinel, and the sentinel return of a valid id
     * (the file scope parent) stays quiet. */
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t scope = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_parent(t, 0u) == SC_SCOPE_NONE);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, scope), 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);

    SC_TEST_ASSERT(sc_symbol_scope_parent(t, scope + 1u) == SC_SCOPE_NONE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_symbol_scope_parent(t, 9999u) == SC_SCOPE_NONE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    /* a valid id still works after the aborts */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(t, scope), 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    sc_symbol_table_destroy(t);
}

static void scope_kind_invalid_id_fatals(void)
{
    /* Out of range scope ids abort the contract for the kind accessor
     * too: a fatal diagnostic plus the defensive file kind return. */
    SC_SymbolTable *t = sc_symbol_table_create();
    uint32_t scope = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, 0u) == SC_SCOPE_FILE);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_PROTOTYPE, &scope) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, scope) == SC_SCOPE_PROTOTYPE);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);

    SC_TEST_ASSERT(sc_symbol_scope_kind(t, scope + 1u) == SC_SCOPE_FILE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, 9999u) == SC_SCOPE_FILE);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    /* a valid id still works after the aborts */
    SC_TEST_ASSERT(sc_symbol_scope_kind(t, scope) == SC_SCOPE_PROTOTYPE);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);
    sc_symbol_table_destroy(t);
}

static void get_invalid_index_fatals(void)
{
    /* The sentinel index and indices past the live watermark abort
     * the contract: a fatal diagnostic plus NULL; a pop invalidates
     * records it rewinds past. */
    SC_SymbolTable *t = sc_symbol_table_create();
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    uint32_t scope = 0u;
    uint32_t before = test_diag_errors;

    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_symbol_scope_push(t, SC_SCOPE_BLOCK, &scope) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_insert(t, SC_NS_ORDINARY, 1u, SC_SYMBOL_OBJECT,
                                    1u, SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(index, 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);

    /* the sentinel index aborts */
    SC_TEST_ASSERT(sc_symbol_get(t, SC_SYMBOL_INDEX_NONE) == NULL);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    /* an index at the live watermark aborts */
    SC_TEST_ASSERT(sc_symbol_get(t, 1u) == NULL);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    /* a valid index still works between the aborts */
    SC_TEST_ASSERT(sc_symbol_get(t, index) != NULL);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before);

    /* the pop rewinds the array below the record: its index is now
     * out of range (the header lifetime contract) */
    SC_TEST_ASSERT(sc_symbol_scope_pop(t) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(t), 0u);
    SC_TEST_ASSERT(sc_symbol_get(t, index) == NULL);
    SC_TEST_ASSERT(test_diag_errors > before);
    sc_symbol_table_destroy(t);
}

/* ---- suite ------------------------------------------------------------ */

const SC_Test sc_symbol_test_table[] = {
    { "symbol/suite_setup", symbol_suite_setup },
    { "symbol/file_scope_is_scope_zero", file_scope_is_scope_zero },
    { "symbol/create_destroy_recreate", create_destroy_recreate },
    { "symbol/second_create_rejected", second_create_rejected },
    { "symbol/destroy_null_and_dead_table", destroy_null_and_dead_table },
    { "symbol/scope_push_every_kind", scope_push_every_kind },
    { "symbol/scope_push_invalid_arguments",
      scope_push_invalid_arguments },
    { "symbol/pop_file_scope_rejected", pop_file_scope_rejected },
    { "symbol/pop_out_of_order_rejected", pop_out_of_order_rejected },
    { "symbol/pop_null_table_rejected", pop_null_table_rejected },
    { "symbol/scope_stack_growth", scope_stack_growth },
    { "symbol/scope_id_slot_reuse_after_pop",
      scope_id_slot_reuse_after_pop },
    { "symbol/insert_and_lookup_ordinary", insert_and_lookup_ordinary },
    { "symbol/insert_name_zero_rejected", insert_name_zero_rejected },
    { "symbol/insert_null_arguments_and_dead_table",
      insert_null_arguments_and_dead_table },
    { "symbol/insert_reserved_kinds_rejected",
      insert_reserved_kinds_rejected },
    { "symbol/insert_reserved_namespaces_rejected",
      insert_reserved_namespaces_rejected },
    { "symbol/enumerator_binding", enumerator_binding },
    { "symbol/flags_round_trip", flags_round_trip },
    { "symbol/lookup_null_and_invalid_arguments",
      lookup_null_and_invalid_arguments },
    { "symbol/same_scope_exists_returns_existing",
      same_scope_exists_returns_existing },
    { "symbol/same_scope_exists_after_shadow",
      same_scope_exists_after_shadow },
    { "symbol/typedef_redeclaration_caller_decision",
      typedef_redeclaration_caller_decision },
    { "symbol/same_scope_exists_across_rehash",
      same_scope_exists_across_rehash },
    { "symbol/shadowing_nested_restore_three_levels",
      shadowing_nested_restore_three_levels },
    { "symbol/shadowed_typedef_vs_object_kinds",
      shadowed_typedef_vs_object_kinds },
    { "symbol/tag_vs_ordinary_namespaces_independent",
      tag_vs_ordinary_namespaces_independent },
    { "symbol/watermark_rewind_counts", watermark_rewind_counts },
    { "symbol/dead_capacity_reuse_after_pop",
      dead_capacity_reuse_after_pop },
    { "symbol/count_invariants_through_cycles",
      count_invariants_through_cycles },
    { "symbol/tombstone_reuse_after_pop", tombstone_reuse_after_pop },
    { "symbol/undo_across_rehash_growth", undo_across_rehash_growth },
    { "symbol/probe_run_safety_after_pop", probe_run_safety_after_pop },
    { "symbol/scope_parent_invalid_id_fatals",
      scope_parent_invalid_id_fatals },
    { "symbol/scope_kind_invalid_id_fatals",
      scope_kind_invalid_id_fatals },
    { "symbol/get_invalid_index_fatals", get_invalid_index_fatals },
};

const size_t sc_symbol_test_table_count =
    sizeof(sc_symbol_test_table) / sizeof(sc_symbol_test_table[0]);
