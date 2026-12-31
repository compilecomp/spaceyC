#include "interner.h"
#include "symbol.h"
#include "type.h"
#include "scstd/diagnostic.h"
#include "scstd/string.h"
#include "test_harness.h"

#include <stddef.h>
/*
 * Semantic cross module tests (src/interner.h, src/type.h, and
 * src/symbol.h contracts; design sections 1.3, 3.3, 3.4, 3.5, and 4.8).
 *
 * These are integration tests for the three wave 3 singletons driven
 * together the way the milestone M4 parser will drive them: the
 * interner produces name ids from spellings, the type table produces
 * type ids from constructors, and the symbol table binds the two ids
 * through scopes. Every scenario below is a declaration sequence the
 * parser will later replay: a typedef shadowed by an object, a tag and
 * an ordinary identifier sharing one spelling, a typedef binding both
 * namespaces to one tag type, nested typedef redeclarations, a function
 * prototype scope for parameters, enumerator constants, and pointer,
 * qualified, and array types round tripped through symbol records.
 * No new API surface is used: only the three frozen contracts.
 *
 * Every test creates the three singletons fresh and destroys them at
 * the end (each is one live instance per its module notes; the
 * interner resets, the two tables reject a second create). Every
 * lookup is verified after every push and pop boundary. No heap, no
 * stdio: the counting diagnostic sink is the only side channel,
 * exactly like tests/preprocessor/interner_test.c. No path here is
 * fatal by contract, so every test asserts that no diagnostic fired.
 *
 * The helpers are void functions with out parameters because the
 * harness assert macros return void: a failing check inside a helper
 * must leave the caller through the macro, never through a value.
 *
 * Growth facts documented by src/type.c and src/symbol.c: the type
 * table starts with 32 buckets at a 3/4 load factor, so its rehashes
 * run when the 24th and 48th records are interned; the symbol table
 * starts with 16 cells at a 3/4 load factor over occupied cells, so
 * its rehashes run when the 12th and 24th distinct keys are bound. The
 * stress test interns 55 type records (two type rehashes) and binds 40
 * file scope keys plus 20 shadowing bindings in a block (two symbol
 * rehashes), then verifies every binding after the pop restores them.
 *
 * <string.h> is not included: scstd/string.h shadows it under -Iscstd;
 * local helpers avoid libc entirely.
 */

static uint32_t test_diag_errors;

static size_t test_strlen(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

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

static void semantic_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

static SC_String str(const char *s)
{
    SC_String out;
    out.data = s;
    out.length = test_strlen(s);
    return out;
}

/*
 * Creates the three singletons in parser order: the interner owns the
 * spellings, the type table owns the type ids, and the symbol table
 * creates with the file scope already pushed as scope 0.
 */
static void semantic_create(SC_Interner **in, SC_TypeTable **types,
                            SC_SymbolTable **symbols)
{
    *in = sc_interner_create();
    *types = sc_type_table_create();
    *symbols = sc_symbol_table_create();
    SC_TEST_ASSERT(*in != NULL);
    SC_TEST_ASSERT(*types != NULL);
    SC_TEST_ASSERT(*symbols != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(*symbols), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(*types),
                          (uint64_t)SC_TYPE_ID_BUILTIN_LAST);
}

/* Destroys the singletons in reverse order. All three are no ops on
 * a NULL argument or a dead table. */
static void semantic_destroy(SC_Interner *in, SC_TypeTable *types,
                             SC_SymbolTable *symbols)
{
    sc_symbol_table_destroy(symbols);
    sc_type_table_destroy(types);
    sc_interner_destroy(in);
}

/* Interns one spelling and asserts a nonzero id came back. */
static void intern_name(SC_Interner *in, const char *spelling, uint32_t *id)
{
    SC_TEST_ASSERT(sc_interner_intern(in, str(spelling), id) == SC_OK);
    SC_TEST_ASSERT(*id != 0u);
}

/*
 * Binds one (namespace, name) key in the current scope, asserts the
 * expected insertion outcome, and reports the record index. The
 * declaration sequences below read as C source because of this helper.
 * Expected O(1) per call; the symbol table amortizes its own growth.
 */
static void bind_symbol(SC_SymbolTable *t, SC_SymNamespace ns,
                        uint32_t name_id, SC_SymbolKind kind,
                        uint32_t type_id, uint16_t flags,
                        SC_SymbolInsertStatus expected, uint32_t *index)
{
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t out = SC_SYMBOL_INDEX_NONE;

    SC_TEST_ASSERT(sc_symbol_insert(t, ns, name_id, kind, type_id, flags,
                                     &status, &out) == SC_OK);
    SC_TEST_ASSERT(status == expected);
    SC_TEST_ASSERT(out != SC_SYMBOL_INDEX_NONE);
    *index = out;
}

/*
 * Looks up a key that MUST be bound and reports the live record.
 * Expected O(1); asserts the sentinel never escapes.
 */
static void visible(SC_SymbolTable *t, SC_SymNamespace ns, uint32_t name_id,
                    const SC_Symbol **out)
{
    uint32_t index = sc_symbol_lookup(t, ns, name_id);

    SC_TEST_ASSERT(index != SC_SYMBOL_INDEX_NONE);
    *out = sc_symbol_get(t, index);
    SC_TEST_ASSERT(*out != NULL);
}

/* Asserts a key is unbound in every enclosing scope. */
static void unbound(SC_SymbolTable *t, SC_SymNamespace ns, uint32_t name_id)
{
    SC_TEST_ASSERT(sc_symbol_lookup(t, ns, name_id) ==
                   SC_SYMBOL_INDEX_NONE);
}

/* ---- typedef shadowed by an object ------------------------------------- */

static void typedef_shadowed_by_object(void)
{
    /* `typedef unsigned long size_type;` at file scope; a block scope
     * object of the same spelling hides it; pop restores the typedef
     * record exactly, and a duplicate binding inside the block reports
     * the existing record without touching the table. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t size_type = 0u;
    uint32_t typedef_index = 0u;
    uint32_t object_index = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "size_type", &size_type);

    /* typedef unsigned long size_type; */
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_TYPEDEF,
                (uint32_t)SC_TYPE_ID_ULONG, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &typedef_index);
    SC_TEST_ASSERT_EQ_U64(typedef_index, 0u);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT_EQ_U64(record->name_id, size_type);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT_EQ_U64(record->stack_offset, 0);
    SC_TEST_ASSERT_EQ_U64(record->flags, SC_SYMBOL_FLAG_NONE);

    /* The typedef type id is the builtin unsigned long row. */
    type = sc_type_get(types, (uint32_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_INTEGER);
    SC_TEST_ASSERT_EQ_U64(type->size, 8u);
    SC_TEST_ASSERT_EQ_U64(type->alignment, 8u);

    /* { double size_type; } shadows the typedef inside a block. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(scope, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(symbols), 1u);
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_DOUBLE, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_SHADOWED, &object_index);
    SC_TEST_ASSERT(object_index != typedef_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_DOUBLE);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);

    /* A second binding of the same key in the same scope reports the
     * existing record and leaves the table unchanged. */
    {
        SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
        uint32_t index = SC_SYMBOL_INDEX_NONE;

        SC_TEST_ASSERT(sc_symbol_insert(symbols, SC_NS_ORDINARY, size_type,
                                        SC_SYMBOL_OBJECT,
                                        (uint32_t)SC_TYPE_ID_INT,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
        SC_TEST_ASSERT_EQ_U64(index, object_index);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    }

    /* Pop: the typedef is visible again with its original record. */
    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(symbols), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                            size_type),
                          typedef_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 1u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- tag and ordinary identifier coexist ------------------------------- */

static void tag_and_ordinary_coexist(void)
{
    /* `struct Node;` declares the tag while `int Node;` binds the same
     * spelling in the ordinary namespace: the two key spaces hold two
     * distinct records for one name id. A block redeclares the tag;
     * pop restores the file scope tag while the ordinary binding is
     * untouched. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t node = 0u;
    uint32_t tag_id = 0u;
    uint32_t tag_index = 0u;
    uint32_t object_index = 0u;
    uint32_t block_tag_index = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "Node", &node);

    /* struct Node; */
    SC_TEST_ASSERT(sc_type_tag(types, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    type = sc_type_get(types, tag_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_STRUCT);
    SC_TEST_ASSERT_EQ_U64(type->size, 0u);
    SC_TEST_ASSERT_EQ_U64(type->alignment, 0u);
    SC_TEST_ASSERT_EQ_U64(type->base_type, 0u);
    SC_TEST_ASSERT(!sc_type_is_complete(types, tag_id));

    bind_symbol(symbols, SC_NS_TAG, node, SC_SYMBOL_TAG, tag_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &tag_index);
    /* int Node; */
    bind_symbol(symbols, SC_NS_ORDINARY, node, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &object_index);
    SC_TEST_ASSERT(tag_index != object_index);

    visible(symbols, SC_NS_TAG, node, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TAG);
    SC_TEST_ASSERT_EQ_U64(record->type_id, tag_id);
    SC_TEST_ASSERT_EQ_U64(record->name_id, node);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    visible(symbols, SC_NS_ORDINARY, node, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint32_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->name_id, node);

    /* The name id resolves back to the spelling the record stores. */
    {
        SC_String spelling = sc_interner_spelling(in, record->name_id);

        SC_TEST_ASSERT(sc_str_equal(spelling, str("Node")));
    }

    /* { struct Node; } redeclares the tag inside a block. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    bind_symbol(symbols, SC_NS_TAG, node, SC_SYMBOL_TAG, tag_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_SHADOWED, &block_tag_index);
    SC_TEST_ASSERT(block_tag_index != tag_index);
    visible(symbols, SC_NS_TAG, node, &record);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    SC_TEST_ASSERT_EQ_U64(record->type_id, tag_id);
    /* The ordinary namespace is untouched by tag activity. */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, node),
                          object_index);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_TAG, node),
                          tag_index);
    visible(symbols, SC_NS_TAG, node, &record);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, node),
                          object_index);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- typedef struct binds the tag type --------------------------------- */

static void typedef_struct_binds_tag_type(void)
{
    /* `typedef struct Node Node;` binds the tag namespace and the
     * ordinary namespace to the same incomplete tag record, then
     * `Node *head;` interns a pointer to the incomplete tag type and
     * binds it in a block that pops without a trace. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t node = 0u;
    uint32_t head = 0u;
    uint32_t tag_id = 0u;
    uint32_t ptr_id = 0u;
    uint32_t ptr_again = 0u;
    uint32_t tag_index = 0u;
    uint32_t typedef_index = 0u;
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "Node", &node);

    /* typedef struct Node Node; */
    SC_TEST_ASSERT(sc_type_tag(types, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    bind_symbol(symbols, SC_NS_TAG, node, SC_SYMBOL_TAG, tag_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &tag_index);
    bind_symbol(symbols, SC_NS_ORDINARY, node, SC_SYMBOL_TYPEDEF, tag_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &typedef_index);
    SC_TEST_ASSERT(tag_index != typedef_index);

    /* Both namespaces see the same tag type id. */
    visible(symbols, SC_NS_TAG, node, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TAG);
    SC_TEST_ASSERT_EQ_U64(record->type_id, tag_id);
    visible(symbols, SC_NS_ORDINARY, node, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT_EQ_U64(record->type_id, tag_id);
    SC_TEST_ASSERT(!sc_type_is_complete(types, tag_id));

    /* A pointer to the incomplete tag pointee is complete itself. */
    SC_TEST_ASSERT(sc_type_pointer(types, tag_id, SC_TYPE_QUAL_NONE,
                                   &ptr_id) == SC_OK);
    type = sc_type_get(types, ptr_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(type->base_type, tag_id);
    SC_TEST_ASSERT_EQ_U64(type->size, 8u);
    SC_TEST_ASSERT_EQ_U64(type->alignment, 8u);
    SC_TEST_ASSERT(sc_type_is_complete(types, ptr_id));

    /* Canonicalization: reinterning the descriptor returns the id. */
    SC_TEST_ASSERT(sc_type_pointer(types, tag_id, SC_TYPE_QUAL_NONE,
                                   &ptr_again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(ptr_again, ptr_id);

    /* { Node *head; } binds the pointer type in a block scope. */
    intern_name(in, "head", &head);
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    bind_symbol(symbols, SC_NS_ORDINARY, head, SC_SYMBOL_OBJECT, ptr_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    visible(symbols, SC_NS_ORDINARY, head, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, ptr_id);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    unbound(symbols, SC_NS_ORDINARY, head);
    /* The typedef survives the block that used it. */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, node),
                          typedef_index);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), 17u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- nested typedef redeclarations ------------------------------------- */

static void nested_typedef_redeclarations(void)
{
    /* Nested block scopes redeclare the typedef name to different type
     * ids: unsigned long at file scope, int in the first block,
     * unsigned char in the second, and a pointer to unsigned long in
     * the third. Each pop restores the exact previous record, and an
     * identical redeclaration in one scope reports the existing record
     * (the caller decides legality; C23 permits it for one type). */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t size_type = 0u;
    uint32_t ptr_ulong = 0u;
    uint32_t file_index = 0u;
    uint32_t block1_index = 0u;
    uint32_t block2_index = 0u;
    uint32_t block3_index = 0u;
    uint32_t scope1 = 0u;
    uint32_t scope2 = 0u;
    uint32_t scope3 = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "size_type", &size_type);

    /* typedef unsigned long size_type; (file scope) */
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_TYPEDEF,
                (uint32_t)SC_TYPE_ID_ULONG, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &file_index);

    /* { typedef int size_type; } */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope1) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(scope1, 1u);
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_TYPEDEF,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_SHADOWED, &block1_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);

    /* The same typedef redeclared to the same type in one scope is the
     * caller's decision: the taxonomy reports the existing record. */
    {
        SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
        uint32_t index = SC_SYMBOL_INDEX_NONE;

        SC_TEST_ASSERT(sc_symbol_insert(symbols, SC_NS_ORDINARY, size_type,
                                        SC_SYMBOL_TYPEDEF,
                                        (uint32_t)SC_TYPE_ID_INT,
                                        SC_SYMBOL_FLAG_NONE, &status,
                                        &index) == SC_OK);
        SC_TEST_ASSERT(status == SC_SYMBOL_SAME_SCOPE_EXISTS);
        SC_TEST_ASSERT_EQ_U64(index, block1_index);
        SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    }

    /* { { typedef unsigned char size_type; } } */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope2) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(scope2, 2u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(symbols, scope2), scope1);
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_TYPEDEF,
                (uint32_t)SC_TYPE_ID_UCHAR, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_SHADOWED, &block2_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_UCHAR);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 2u);

    /* The innermost redeclaration is a constructed pointer to
     * unsigned long. */
    SC_TEST_ASSERT(sc_type_pointer(types, (uint32_t)SC_TYPE_ID_ULONG,
                                   SC_TYPE_QUAL_NONE, &ptr_ulong) == SC_OK);
    type = sc_type_get(types, ptr_ulong);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(type->base_type, (uint64_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope3) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(scope3, 3u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(symbols, scope3), scope2);
    bind_symbol(symbols, SC_NS_ORDINARY, size_type, SC_SYMBOL_TYPEDEF,
                ptr_ulong, SC_SYMBOL_FLAG_NONE, SC_SYMBOL_SHADOWED,
                &block3_index);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                            size_type),
                          block3_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, ptr_ulong);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 3u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 4u);

    /* Every pop boundary restores the exact previous binding. */
    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                            size_type),
                          block2_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_UCHAR);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 2u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                            size_type),
                          block1_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(symbols), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                            size_type),
                          file_index);
    visible(symbols, SC_NS_ORDINARY, size_type, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TYPEDEF);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 1u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- function prototype scope ------------------------------------------- */

static void prototype_scope_parameters(void)
{
    /* `int count;` at file scope, then `void consume(size_type n,
     * const char *p, int count);` binds the function name at file
     * scope and its parameters inside a prototype scope. The pop
     * removes the parameters without a trace and restores the file
     * scope object that the third parameter hid. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t consume = 0u;
    uint32_t n = 0u;
    uint32_t p = 0u;
    uint32_t count = 0u;
    uint32_t const_char = 0u;
    uint32_t param_ptr = 0u;
    uint32_t fn_id = 0u;
    uint32_t count_index = 0u;
    uint32_t consume_index = 0u;
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "consume", &consume);
    intern_name(in, "n", &n);
    intern_name(in, "p", &p);
    intern_name(in, "count", &count);

    /* int count; */
    bind_symbol(symbols, SC_NS_ORDINARY, count, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_INT,
                (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                           SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                           SC_SYMBOL_FLAG_TENTATIVE),
                SC_SYMBOL_INSERTED, &count_index);
    visible(symbols, SC_NS_ORDINARY, count, &record);
    SC_TEST_ASSERT_EQ_U64(record->flags,
                          (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                                     SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                                     SC_SYMBOL_FLAG_TENTATIVE));

    /* void consume(unsigned long n, const char *p, int count); */
    SC_TEST_ASSERT(sc_type_qualified(types, (uint32_t)SC_TYPE_ID_CHAR,
                                     SC_TYPE_QUAL_CONST, &const_char) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(types, const_char, SC_TYPE_QUAL_NONE,
                                   &param_ptr) == SC_OK);
    {
        uint32_t params[2];
        uint32_t out_params[2];
        size_t out_count = 0u;

        params[0] = (uint32_t)SC_TYPE_ID_ULONG;
        params[1] = param_ptr;
        SC_TEST_ASSERT(sc_type_function(types, (uint32_t)SC_TYPE_ID_VOID,
                                        params, 2u, &fn_id) == SC_OK);
        type = sc_type_get(types, fn_id);
        SC_TEST_ASSERT(type != NULL);
        SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_FUNCTION);
        SC_TEST_ASSERT_EQ_U64(type->base_type, (uint64_t)SC_TYPE_ID_VOID);
        SC_TEST_ASSERT_EQ_U64(type->size, 0u);
        SC_TEST_ASSERT_EQ_U64(type->alignment, 1u);

        /* The parameter list copies out exactly; a short buffer fails
         * with SC_LIMIT_EXCEEDED and copies nothing. */
        SC_TEST_ASSERT(sc_type_function_params(types, fn_id, out_params,
                                                2u, &out_count) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(out_count, 2u);
        SC_TEST_ASSERT_EQ_U64(out_params[0], (uint64_t)SC_TYPE_ID_ULONG);
        SC_TEST_ASSERT_EQ_U64(out_params[1], param_ptr);
        out_count = 0u;
        out_params[0] = 0u;
        out_params[1] = 0u;
        SC_TEST_ASSERT(sc_type_function_params(types, fn_id, out_params, 1u,
                                                &out_count) ==
                       SC_LIMIT_EXCEEDED);
        SC_TEST_ASSERT_EQ_U64(out_count, 2u);
        SC_TEST_ASSERT_EQ_U64(out_params[0], 0u);
        SC_TEST_ASSERT_EQ_U64(out_params[1], 0u);
    }
    bind_symbol(symbols, SC_NS_ORDINARY, consume, SC_SYMBOL_FUNCTION, fn_id,
                (uint16_t)SC_SYMBOL_FLAG_EXTERNAL_LINKAGE,
                SC_SYMBOL_INSERTED, &consume_index);
    visible(symbols, SC_NS_ORDINARY, consume, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_FUNCTION);
    SC_TEST_ASSERT_EQ_U64(record->type_id, fn_id);

    /* The parameter bindings live in the prototype scope. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_PROTOTYPE,
                                        &scope) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(scope, 1u);
    SC_TEST_ASSERT(sc_symbol_scope_kind(symbols, scope) ==
                   SC_SCOPE_PROTOTYPE);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_parent(symbols, scope), 0u);
    bind_symbol(symbols, SC_NS_ORDINARY, n, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_ULONG, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, p, SC_SYMBOL_OBJECT, param_ptr,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, count, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_SHADOWED, &slot);
    visible(symbols, SC_NS_ORDINARY, n, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    visible(symbols, SC_NS_ORDINARY, p, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, param_ptr);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    visible(symbols, SC_NS_ORDINARY, count, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    /* The function name stays visible from inside the prototype. */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, consume),
                          consume_index);
    /* Five live records: two at file scope and three parameters. */
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 5u);

    /* Pop: the parameters vanish and the file scope count returns. */
    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(symbols), 0u);
    unbound(symbols, SC_NS_ORDINARY, n);
    unbound(symbols, SC_NS_ORDINARY, p);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, count),
                          count_index);
    visible(symbols, SC_NS_ORDINARY, count, &record);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->flags,
                          (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                                     SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                                     SC_SYMBOL_FLAG_TENTATIVE));
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    /* 18 records: the 15 builtins plus a const char, a pointer to it,
     * and the function type. */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), 18u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- enumerator constants ------------------------------------------------ */

static void enumerator_constants_are_int(void)
{
    /* `enum Color { RED, GREEN, BLUE };` binds the tag in the tag
     * namespace and binds every enumerator as an int typed constant in
     * the enclosing (file) scope. A block shadow of RED pops back to
     * the enumerator record. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t color = 0u;
    uint32_t red = 0u;
    uint32_t green = 0u;
    uint32_t blue = 0u;
    uint32_t enum_id = 0u;
    uint32_t red_index = 0u;
    uint32_t green_index = 0u;
    uint32_t blue_index = 0u;
    uint32_t shadow_index = 0u;
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "Color", &color);
    intern_name(in, "RED", &red);
    intern_name(in, "GREEN", &green);
    intern_name(in, "BLUE", &blue);

    /* enum Color { RED, GREEN, BLUE }; */
    SC_TEST_ASSERT(sc_type_tag(types, SC_TYPE_ENUM, &enum_id) == SC_OK);
    type = sc_type_get(types, enum_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_ENUM);
    SC_TEST_ASSERT(!sc_type_is_complete(types, enum_id));
    bind_symbol(symbols, SC_NS_TAG, color, SC_SYMBOL_TAG, enum_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);

    bind_symbol(symbols, SC_NS_ORDINARY, red, SC_SYMBOL_ENUMERATOR,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &red_index);
    bind_symbol(symbols, SC_NS_ORDINARY, green, SC_SYMBOL_ENUMERATOR,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &green_index);
    bind_symbol(symbols, SC_NS_ORDINARY, blue, SC_SYMBOL_ENUMERATOR,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &blue_index);
    SC_TEST_ASSERT(red_index != green_index);
    SC_TEST_ASSERT(green_index != blue_index);

    visible(symbols, SC_NS_ORDINARY, red, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_ENUMERATOR);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    visible(symbols, SC_NS_ORDINARY, green, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    visible(symbols, SC_NS_ORDINARY, blue, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);

    /* The tag namespace and the enumerator namespace are independent. */
    unbound(symbols, SC_NS_ORDINARY, color);
    unbound(symbols, SC_NS_TAG, red);
    visible(symbols, SC_NS_TAG, color, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_TAG);
    SC_TEST_ASSERT_EQ_U64(record->type_id, enum_id);

    /* { double RED; } shadows one enumerator inside a block. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    bind_symbol(symbols, SC_NS_ORDINARY, red, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_DOUBLE, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_SHADOWED, &shadow_index);
    SC_TEST_ASSERT(shadow_index != red_index);
    visible(symbols, SC_NS_ORDINARY, red, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, red),
                          red_index);
    visible(symbols, SC_NS_ORDINARY, red, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_ENUMERATOR);
    SC_TEST_ASSERT_EQ_U64(record->type_id, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), 16u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- pointer and qualified round trips ---------------------------------- */

static void pointer_qualified_round_trip(void)
{
    /* `const int ci; int * restrict rp; char *s; const char *cs;
     * char * const lock; const volatile unsigned long cv;` intern
     * qualified and pointer records, bind them as object type ids, and
     * verify the descriptors through the symbol records after the
     * block that holds half of them pops. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t ci = 0u;
    uint32_t rp = 0u;
    uint32_t s = 0u;
    uint32_t cs = 0u;
    uint32_t lock = 0u;
    uint32_t cv = 0u;
    uint32_t ci_id = 0u;
    uint32_t rp_id = 0u;
    uint32_t s_id = 0u;
    uint32_t cs_id = 0u;
    uint32_t lock_id = 0u;
    uint32_t cv_id = 0u;
    uint32_t const_char = 0u;
    uint32_t idempotent = 0u;
    uint32_t count_before = 0u;
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "ci", &ci);
    intern_name(in, "rp", &rp);
    intern_name(in, "s", &s);
    intern_name(in, "cs", &cs);
    intern_name(in, "lock", &lock);
    intern_name(in, "cv", &cv);

    /* const int */
    SC_TEST_ASSERT(sc_type_qualified(types, (uint32_t)SC_TYPE_ID_INT,
                                     SC_TYPE_QUAL_CONST, &ci_id) == SC_OK);
    SC_TEST_ASSERT(ci_id != (uint32_t)SC_TYPE_ID_INT);
    type = sc_type_get(types, ci_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_INTEGER);
    SC_TEST_ASSERT_EQ_U64(type->size, 4u);
    SC_TEST_ASSERT_EQ_U64(type->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, ci_id),
                          SC_TYPE_QUAL_CONST);
    /* Idempotent requalification returns the same id without a record. */
    count_before = (uint32_t)sc_type_table_count(types);
    SC_TEST_ASSERT(sc_type_qualified(types, ci_id, SC_TYPE_QUAL_CONST,
                                     &idempotent) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(idempotent, ci_id);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), count_before);

    /* int * restrict */
    SC_TEST_ASSERT(sc_type_pointer(types, (uint32_t)SC_TYPE_ID_INT,
                                   SC_TYPE_QUAL_RESTRICT, &rp_id) == SC_OK);
    type = sc_type_get(types, rp_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(type->base_type, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, rp_id),
                          SC_TYPE_QUAL_RESTRICT);

    /* char * and const char * and char * const: three distinct
     * pointers over one pointee size. */
    SC_TEST_ASSERT(sc_type_pointer(types, (uint32_t)SC_TYPE_ID_CHAR,
                                   SC_TYPE_QUAL_NONE, &s_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(types, (uint32_t)SC_TYPE_ID_CHAR,
                                     SC_TYPE_QUAL_CONST, &const_char) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(types, const_char, SC_TYPE_QUAL_NONE,
                                   &cs_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(types, (uint32_t)SC_TYPE_ID_CHAR,
                                   SC_TYPE_QUAL_CONST, &lock_id) == SC_OK);
    SC_TEST_ASSERT(s_id != cs_id);
    SC_TEST_ASSERT(cs_id != lock_id);
    SC_TEST_ASSERT(s_id != lock_id);
    type = sc_type_get(types, cs_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->base_type, const_char);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, cs_id),
                          SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, const_char),
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, lock_id),
                          SC_TYPE_QUAL_CONST);

    /* const volatile unsigned long */
    SC_TEST_ASSERT(sc_type_qualified(types, (uint32_t)SC_TYPE_ID_ULONG,
                                     (uint16_t)(SC_TYPE_QUAL_CONST |
                                                SC_TYPE_QUAL_VOLATILE),
                                     &cv_id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(types, cv_id),
                          (uint16_t)(SC_TYPE_QUAL_CONST |
                                     SC_TYPE_QUAL_VOLATILE));

    /* File scope declarations. */
    bind_symbol(symbols, SC_NS_ORDINARY, ci, SC_SYMBOL_OBJECT, ci_id,
                (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                           SC_SYMBOL_FLAG_EXTERNAL_LINKAGE),
                SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, rp, SC_SYMBOL_OBJECT, rp_id,
                (uint16_t)SC_SYMBOL_FLAG_STATIC_STORAGE,
                SC_SYMBOL_INSERTED, &slot);

    /* Block scope declarations. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    bind_symbol(symbols, SC_NS_ORDINARY, s, SC_SYMBOL_OBJECT, s_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, cs, SC_SYMBOL_OBJECT, cs_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, lock, SC_SYMBOL_OBJECT, lock_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    bind_symbol(symbols, SC_NS_ORDINARY, cv, SC_SYMBOL_OBJECT, cv_id,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_INSERTED, &slot);
    visible(symbols, SC_NS_ORDINARY, s, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, s_id);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    visible(symbols, SC_NS_ORDINARY, cs, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, cs_id);
    visible(symbols, SC_NS_ORDINARY, lock, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, lock_id);
    visible(symbols, SC_NS_ORDINARY, cv, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, cv_id);

    /* Pop: the block objects vanish, the file objects survive. */
    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    unbound(symbols, SC_NS_ORDINARY, s);
    unbound(symbols, SC_NS_ORDINARY, cs);
    unbound(symbols, SC_NS_ORDINARY, lock);
    unbound(symbols, SC_NS_ORDINARY, cv);
    visible(symbols, SC_NS_ORDINARY, ci, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, ci_id);
    visible(symbols, SC_NS_ORDINARY, rp, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, rp_id);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), 22u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- array declarations -------------------------------------------------- */

static void array_declarations_round_trip(void)
{
    /* `int table[8];` and `extern char msg[];` intern a complete and an
     * incomplete array record and round trip them through symbol
     * records; a block redeclares table as a pointer and the pop
     * restores the array binding. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t table = 0u;
    uint32_t msg = 0u;
    uint32_t arr_id = 0u;
    uint32_t msg_id = 0u;
    uint32_t zero_id = 0u;
    uint32_t ptr_int = 0u;
    uint32_t table_index = 0u;
    uint32_t msg_index = 0u;
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    const SC_Symbol *record = NULL;
    const SC_Type *type = NULL;

    semantic_create(&in, &types, &symbols);
    intern_name(in, "table", &table);
    intern_name(in, "msg", &msg);

    /* int table[8]; */
    SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_INT, 8u,
                                 SC_TYPE_QUAL_NONE, &arr_id) == SC_OK);
    type = sc_type_get(types, arr_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->kind, (uint64_t)SC_TYPE_ARRAY);
    SC_TEST_ASSERT_EQ_U64(type->base_type, (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(type->size, 32u); /* 8 elements of size 4 */
    SC_TEST_ASSERT_EQ_U64(type->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, arr_id), 8u);
    SC_TEST_ASSERT(sc_type_is_complete(types, arr_id));

    /* extern char msg[]; */
    SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_CHAR,
                                 SC_TYPE_ARRAY_INCOMPLETE, SC_TYPE_QUAL_NONE,
                                 &msg_id) == SC_OK);
    type = sc_type_get(types, msg_id);
    SC_TEST_ASSERT(type != NULL);
    SC_TEST_ASSERT_EQ_U64(type->size, 0u);
    SC_TEST_ASSERT_EQ_U64(type->alignment, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, msg_id),
                          (uint64_t)SC_TYPE_ARRAY_INCOMPLETE);
    SC_TEST_ASSERT(!sc_type_is_complete(types, msg_id));

    /* A zero length array is a distinct complete record. */
    SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_INT, 0u,
                                 SC_TYPE_QUAL_NONE, &zero_id) == SC_OK);
    SC_TEST_ASSERT(zero_id != msg_id);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, zero_id), 0u);
    SC_TEST_ASSERT(sc_type_is_complete(types, zero_id));

    bind_symbol(symbols, SC_NS_ORDINARY, table, SC_SYMBOL_OBJECT, arr_id,
                (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                           SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                           SC_SYMBOL_FLAG_TENTATIVE),
                SC_SYMBOL_INSERTED, &table_index);
    bind_symbol(symbols, SC_NS_ORDINARY, msg, SC_SYMBOL_OBJECT, msg_id,
                (uint16_t)SC_SYMBOL_FLAG_EXTERNAL_LINKAGE,
                SC_SYMBOL_INSERTED, &msg_index);
    visible(symbols, SC_NS_ORDINARY, table, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, arr_id);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    visible(symbols, SC_NS_ORDINARY, msg, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, msg_id);
    SC_TEST_ASSERT_EQ_U64(record->flags,
                          (uint16_t)SC_SYMBOL_FLAG_EXTERNAL_LINKAGE);

    /* { int *table; } shadows the array with a pointer in a block. */
    SC_TEST_ASSERT(sc_type_pointer(types, (uint32_t)SC_TYPE_ID_INT,
                                   SC_TYPE_QUAL_NONE, &ptr_int) == SC_OK);
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    bind_symbol(symbols, SC_NS_ORDINARY, table, SC_SYMBOL_OBJECT, ptr_int,
                SC_SYMBOL_FLAG_NONE, SC_SYMBOL_SHADOWED, &slot);
    visible(symbols, SC_NS_ORDINARY, table, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, ptr_int);
    SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, msg),
                          msg_index);

    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY, table),
                          table_index);
    visible(symbols, SC_NS_ORDINARY, table, &record);
    SC_TEST_ASSERT_EQ_U64(record->type_id, arr_id);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, record->type_id),
                          8u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 2u);
    /* 19 records: the 15 builtins, two arrays, a zero length array,
     * and the pointer that shadowed table in the block. */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types), 19u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- stress: many declarations across forced growth --------------------- */

/* Forty file scope declarations force two symbol rehashes (the 12th
 * and 24th distinct keys) and, with the 15 builtin rows, 55 interned
 * type records force two type table rehashes (the 24th and 48th
 * records). Twenty of the forty are then shadowed in one block. */
#define SEMANTIC_STRESS_DECLARATIONS 40u
#define SEMANTIC_STRESS_SHADOWED 20u

static void many_declarations_across_rehash(void)
{
    /* Forty distinct `int vN[N];` file scope objects are bound with
     * their distinct array types, forcing growth in both tables; a
     * block shadows the first twenty as double objects and the pop
     * must restore all forty original records, proving the undo log
     * survives the rehashes. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t names[SEMANTIC_STRESS_DECLARATIONS];
    uint32_t type_ids[SEMANTIC_STRESS_DECLARATIONS];
    uint32_t indices[SEMANTIC_STRESS_DECLARATIONS];
    uint32_t slot = 0u;
    uint32_t scope = 0u;
    size_t i;
    const SC_Symbol *record = NULL;

    semantic_create(&in, &types, &symbols);

    /* Intern forty distinct spellings and array types by hand: no
     * stdio, so the names are built digit by digit. */
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        char buffer[16];
        size_t len = 0u;
        uint32_t value = (uint32_t)i;
        char digits[12];
        size_t digit_count = 0u;

        do {
            digits[digit_count++] = (char)('0' + (value % 10u));
            value /= 10u;
        } while (value != 0u && digit_count < sizeof(digits));
        buffer[len++] = 'v';
        while (digit_count != 0u) {
            buffer[len++] = digits[--digit_count];
        }
        {
            SC_String spelling;

            spelling.data = buffer;
            spelling.length = len;
            SC_TEST_ASSERT(sc_interner_intern(in, spelling, &names[i]) ==
                           SC_OK);
            SC_TEST_ASSERT(names[i] != 0u);
        }
        SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_INT,
                                     (uint32_t)i + 1u, SC_TYPE_QUAL_NONE,
                                     &type_ids[i]) == SC_OK);
    }
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in),
                          SEMANTIC_STRESS_DECLARATIONS);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types),
                          (uint64_t)SC_TYPE_ID_BUILTIN_LAST +
                              SEMANTIC_STRESS_DECLARATIONS);

    /* Canonicalization after the rehashes: every descriptor reinterns
     * to the id it received before growth. */
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        uint32_t again = 0u;

        SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_INT,
                                     (uint32_t)i + 1u, SC_TYPE_QUAL_NONE,
                                     &again) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(again, type_ids[i]);
        SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types, type_ids[i]),
                              (uint64_t)i + 1u);
        SC_TEST_ASSERT_EQ_U64(sc_type_get(types, type_ids[i])->size,
                              ((uint64_t)i + 1u) * 4u);
    }

    /* Bind all forty objects in the file scope. */
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        bind_symbol(symbols, SC_NS_ORDINARY, names[i], SC_SYMBOL_OBJECT,
                    type_ids[i],
                    (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                               SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                               SC_SYMBOL_FLAG_TENTATIVE),
                    SC_SYMBOL_INSERTED, &indices[i]);
    }
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols),
                          SEMANTIC_STRESS_DECLARATIONS);
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                               names[i]),
                              indices[i]);
        visible(symbols, SC_NS_ORDINARY, names[i], &record);
        SC_TEST_ASSERT_EQ_U64(record->type_id, type_ids[i]);
        SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    }
    visible(symbols, SC_NS_ORDINARY, names[0u], &record);
    SC_TEST_ASSERT_EQ_U64(record->flags,
                          (uint16_t)(SC_SYMBOL_FLAG_STATIC_STORAGE |
                                     SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                                     SC_SYMBOL_FLAG_TENTATIVE));

    /* A block shadows the first twenty with double objects. */
    SC_TEST_ASSERT(sc_symbol_scope_push(symbols, SC_SCOPE_BLOCK, &scope) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(symbols), 2u);
    for (i = 0u; i < SEMANTIC_STRESS_SHADOWED; ++i) {
        bind_symbol(symbols, SC_NS_ORDINARY, names[i], SC_SYMBOL_OBJECT,
                    (uint32_t)SC_TYPE_ID_DOUBLE, SC_SYMBOL_FLAG_NONE,
                    SC_SYMBOL_SHADOWED, &slot);
    }
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        visible(symbols, SC_NS_ORDINARY, names[i], &record);
        if (i < SEMANTIC_STRESS_SHADOWED) {
            SC_TEST_ASSERT_EQ_U64(record->type_id,
                                  (uint64_t)SC_TYPE_ID_DOUBLE);
            SC_TEST_ASSERT_EQ_U64(record->scope_id, 1u);
        } else {
            SC_TEST_ASSERT_EQ_U64(record->type_id, type_ids[i]);
            SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
        }
    }

    /* Pop: all forty originals return, with their indices intact. */
    SC_TEST_ASSERT(sc_symbol_scope_pop(symbols) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_current(symbols), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols),
                          SEMANTIC_STRESS_DECLARATIONS);
    for (i = 0u; i < SEMANTIC_STRESS_DECLARATIONS; ++i) {
        SC_TEST_ASSERT_EQ_U64(sc_symbol_lookup(symbols, SC_NS_ORDINARY,
                                               names[i]),
                              indices[i]);
        visible(symbols, SC_NS_ORDINARY, names[i], &record);
        SC_TEST_ASSERT_EQ_U64(record->type_id, type_ids[i]);
        SC_TEST_ASSERT_EQ_U64(record->scope_id, 0u);
    }

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- rejections across the three modules -------------------------------- */

static void cross_module_rejections(void)
{
    /* Rejected constructor arguments never produce a type id to bind,
     * and rejected symbol arguments never touch a record: the tables
     * stay empty and a valid declaration still works afterwards. */
    SC_Interner *in;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    uint32_t before = test_diag_errors;
    uint32_t ok = 0u;
    uint32_t slot = 0u;
    uint32_t type_id = 0u;
    SC_SymbolInsertStatus status = SC_SYMBOL_INSERTED;
    uint32_t index = SC_SYMBOL_INDEX_NONE;
    const SC_Symbol *record = NULL;

    semantic_create(&in, &types, &symbols);

    /* Symbol side: the not interned sentinel, reserved namespaces, and
     * reserved kinds are all caller errors. */
    SC_TEST_ASSERT(sc_symbol_insert(symbols, SC_NS_ORDINARY, 0u,
                                    SC_SYMBOL_OBJECT,
                                    (uint32_t)SC_TYPE_ID_INT,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(symbols, SC_NS_LABEL, 1u,
                                    SC_SYMBOL_OBJECT,
                                    (uint32_t)SC_TYPE_ID_INT,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_insert(symbols, SC_NS_ORDINARY, 1u,
                                    SC_SYMBOL_MEMBER,
                                    (uint32_t)SC_TYPE_ID_INT,
                                    SC_SYMBOL_FLAG_NONE, &status,
                                    &index) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_symbol_lookup(symbols, SC_NS_ORDINARY, 0u) ==
                   SC_SYMBOL_INDEX_NONE);

    /* Type side: the not interned type sentinel, a non tag kind, and a
     * restrict qualified scalar are all caller errors. */
    SC_TEST_ASSERT(sc_type_pointer(types, 0u, SC_TYPE_QUAL_NONE,
                                   &type_id) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(types, SC_TYPE_VOID, &type_id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(types, (uint32_t)SC_TYPE_ID_INT,
                                     SC_TYPE_QUAL_RESTRICT,
                                     &type_id) == SC_INVALID_ARGUMENT);
    /* An array size product above UINT32_MAX overflows, never
     * truncates: 0x40000000 elements of size 4 multiply to 2^32. */
    SC_TEST_ASSERT(sc_type_array(types, (uint32_t)SC_TYPE_ID_INT,
                                 0x40000000u, SC_TYPE_QUAL_NONE,
                                 &type_id) == SC_OVERFLOW);

    /* Nothing was interned, interned, or bound by the rejections. */
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(types),
                          (uint64_t)SC_TYPE_ID_BUILTIN_LAST);

    /* A valid declaration still works after the rejections. */
    intern_name(in, "ok", &ok);
    bind_symbol(symbols, SC_NS_ORDINARY, ok, SC_SYMBOL_OBJECT,
                (uint32_t)SC_TYPE_ID_INT, SC_SYMBOL_FLAG_NONE,
                SC_SYMBOL_INSERTED, &slot);
    visible(symbols, SC_NS_ORDINARY, ok, &record);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_SYMBOL_OBJECT);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_count(symbols), 1u);

    SC_TEST_ASSERT_EQ_U64(test_diag_errors, before); /* no diagnostics */
    semantic_destroy(in, types, symbols);
}

/* ---- suite --------------------------------------------------------------- */

const SC_Test sc_semantic_test_table[] = {
    { "semantic/suite_setup", semantic_suite_setup },
    { "semantic/typedef_shadowed_by_object", typedef_shadowed_by_object },
    { "semantic/tag_and_ordinary_coexist", tag_and_ordinary_coexist },
    { "semantic/typedef_struct_binds_tag_type",
      typedef_struct_binds_tag_type },
    { "semantic/nested_typedef_redeclarations",
      nested_typedef_redeclarations },
    { "semantic/prototype_scope_parameters", prototype_scope_parameters },
    { "semantic/enumerator_constants_are_int",
      enumerator_constants_are_int },
    { "semantic/pointer_qualified_round_trip", pointer_qualified_round_trip },
    { "semantic/array_declarations_round_trip",
      array_declarations_round_trip },
    { "semantic/many_declarations_across_rehash",
      many_declarations_across_rehash },
    { "semantic/cross_module_rejections", cross_module_rejections },
};

const size_t sc_semantic_test_table_count =
    sizeof(sc_semantic_test_table) / sizeof(sc_semantic_test_table[0]);
