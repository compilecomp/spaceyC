#include "type.h"
#include "scstd/diagnostic.h"
#include "test_harness.h"

#include <stddef.h>
/*
 * Type table tests (src/type.h contract; design sections 1.3, 3.4,
 * and 4.8). Exhaustive unit coverage for the frozen type descriptor
 * contract: builtin id geometry, pointer, array, function, tag, and
 * qualifier constructors, canonicalization, validation rejections,
 * growth, and the documented abort path.
 *
 * Every test creates a fresh table first and destroys it at the end
 * (the singleton resets between tests, so each test is self
 * contained). No heap, no stdio: the counting diagnostic sink is the
 * only side channel and exists for the sc_type_array_elements abort
 * contract, exactly like tests/preprocessor/interner_test.c tests
 * sc_interner_spelling.
 *
 * Growth facts documented by src/type.c: the table starts with 32
 * buckets and a 3/4 load factor, so the first rehash runs when the
 * 24th record is interned and the later ones at the 48th and 96th
 * records. The growth tests intern 120 distinct arrays (135 records
 * with the 15 builtin rows, three rehashes) and 48 nested pointers
 * (63 records, two rehashes), then relookup every id by reinterning
 * its descriptor.
 *
 * INTEGER aux rank encoding note: `long` and `long long` share size 8
 * and a sign code but are distinct records. These tests verify that
 * distinctness through the public API (builtin ids and full control
 * descriptors built from the header documented sign codes) and never
 * read or rebuild the internal rank bit.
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

static void type_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

/* ---- builtins --------------------------------------------------------- */

static void builtin_ids_and_geometry(void)
{
    /* Design section 1.3 LP64 rows in SC_BuiltinTypeId order: every
     * builtin id resolves to the exact size and alignment. */
    static const struct {
        uint32_t id;
        uint16_t kind;
        uint32_t size;
        uint32_t alignment;
    } rows[] = {
        { .id = (uint32_t)SC_TYPE_ID_VOID, .kind = (uint16_t)SC_TYPE_VOID,
          .size = 0u, .alignment = 1u },
        { .id = (uint32_t)SC_TYPE_ID_BOOL, .kind = (uint16_t)SC_TYPE_BOOL,
          .size = 1u, .alignment = 1u },
        { .id = (uint32_t)SC_TYPE_ID_CHAR, .kind = (uint16_t)SC_TYPE_CHAR,
          .size = 1u, .alignment = 1u },
        { .id = (uint32_t)SC_TYPE_ID_SCHAR, .kind = (uint16_t)SC_TYPE_CHAR,
          .size = 1u, .alignment = 1u },
        { .id = (uint32_t)SC_TYPE_ID_UCHAR, .kind = (uint16_t)SC_TYPE_CHAR,
          .size = 1u, .alignment = 1u },
        { .id = (uint32_t)SC_TYPE_ID_SHORT,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 2u, .alignment = 2u },
        { .id = (uint32_t)SC_TYPE_ID_USHORT,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 2u, .alignment = 2u },
        { .id = (uint32_t)SC_TYPE_ID_INT, .kind = (uint16_t)SC_TYPE_INTEGER,
          .size = 4u, .alignment = 4u },
        { .id = (uint32_t)SC_TYPE_ID_UINT,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 4u, .alignment = 4u },
        { .id = (uint32_t)SC_TYPE_ID_LONG,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 8u, .alignment = 8u },
        { .id = (uint32_t)SC_TYPE_ID_ULONG,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 8u, .alignment = 8u },
        { .id = (uint32_t)SC_TYPE_ID_LLONG,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 8u, .alignment = 8u },
        { .id = (uint32_t)SC_TYPE_ID_ULLONG,
          .kind = (uint16_t)SC_TYPE_INTEGER, .size = 8u, .alignment = 8u },
        { .id = (uint32_t)SC_TYPE_ID_FLOAT,
          .kind = (uint16_t)SC_TYPE_FLOAT, .size = 4u, .alignment = 4u },
        { .id = (uint32_t)SC_TYPE_ID_DOUBLE,
          .kind = (uint16_t)SC_TYPE_FLOAT, .size = 8u, .alignment = 8u },
    };
    SC_TypeTable *t = sc_type_table_create();
    size_t i;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), SC_TYPE_ID_BUILTIN_LAST);
    for (i = 0u; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        const SC_Type *record = sc_type_get(t, rows[i].id);
        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT_EQ_U64(record->kind, rows[i].kind);
        SC_TEST_ASSERT_EQ_U64(record->size, rows[i].size);
        SC_TEST_ASSERT_EQ_U64(record->alignment, rows[i].alignment);
        SC_TEST_ASSERT_EQ_U64(record->base_type, 0u);
        SC_TEST_ASSERT_EQ_U64(record->qualifiers, SC_TYPE_QUAL_NONE);
    }
    /* every builtin id from 1 to the last resolves */
    for (i = 1u; i <= (size_t)SC_TYPE_ID_BUILTIN_LAST; ++i) {
        SC_TEST_ASSERT(sc_type_get(t, (uint32_t)i) != NULL);
    }
    sc_type_table_destroy(t);
}

static void builtin_char_rows_distinct(void)
{
    /* Plain char, signed char, and unsigned char are three distinct C
     * types of one size, so three distinct records. The aux sign code
     * for CHAR is header documented, so full control descriptors
     * reach all three rows. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type descriptor = {
        .base_type = 0u,
        .size = 1u,
        .alignment = 1u,
        .aux_id = (uint32_t)SC_TYPE_SIGN_CHAR_PLAIN,
        .kind = (uint16_t)SC_TYPE_CHAR,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_CHAR);
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_SCHAR);
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_UCHAR);
    /* the three char rows are pairwise distinct */
    SC_TEST_ASSERT(SC_TYPE_ID_CHAR != SC_TYPE_ID_SCHAR);
    SC_TEST_ASSERT(SC_TYPE_ID_CHAR != SC_TYPE_ID_UCHAR);
    SC_TEST_ASSERT(SC_TYPE_ID_SCHAR != SC_TYPE_ID_UCHAR);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t),
                          SC_TYPE_ID_BUILTIN_LAST);
    sc_type_table_destroy(t);
}

static void builtin_record_round_trip(void)
{
    /* Reinterning the stored record of every builtin returns the same
     * id and adds no record. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t i;
    SC_TEST_ASSERT(t != NULL);
    for (i = 1u; i <= (uint32_t)SC_TYPE_ID_BUILTIN_LAST; ++i) {
        const SC_Type *record = sc_type_get(t, i);
        uint32_t id = 0u;
        SC_TEST_ASSERT(record != NULL);
        SC_TEST_ASSERT(sc_type_intern(t, record, NULL, 0u, 0u, &id) ==
                       SC_OK);
        SC_TEST_ASSERT_EQ_U64(id, i);
    }
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), SC_TYPE_ID_BUILTIN_LAST);
    sc_type_table_destroy(t);
}

static void integer_sign_rows_via_full_control(void)
{
    /* INTEGER aux is the header documented sign code, so a minimal
     * full control descriptor canonicalizes onto the builtin row of
     * its size and sign. The 8 byte rows stay pairwise distinct even
     * though long and long long share size and sign. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type descriptor = {
        .base_type = 0u,
        .size = 4u,
        .alignment = 4u,
        .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
        .kind = (uint16_t)SC_TYPE_INTEGER,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_INT);
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_UINT);
    descriptor.size = 2u;
    descriptor.alignment = 2u;
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_SHORT);
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_USHORT);
    descriptor.size = 8u;
    descriptor.alignment = 8u;
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_LONG);
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, SC_TYPE_ID_ULONG);
    /* all four 8 byte integer ids are pairwise distinct records */
    SC_TEST_ASSERT(SC_TYPE_ID_LONG != SC_TYPE_ID_ULONG);
    SC_TEST_ASSERT(SC_TYPE_ID_LONG != SC_TYPE_ID_LLONG);
    SC_TEST_ASSERT(SC_TYPE_ID_LONG != SC_TYPE_ID_ULLONG);
    SC_TEST_ASSERT(SC_TYPE_ID_ULONG != SC_TYPE_ID_LLONG);
    SC_TEST_ASSERT(SC_TYPE_ID_ULONG != SC_TYPE_ID_ULLONG);
    SC_TEST_ASSERT(SC_TYPE_ID_LLONG != SC_TYPE_ID_ULLONG);
    /* every descriptor above matched a builtin row: nothing added */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), SC_TYPE_ID_BUILTIN_LAST);
    sc_type_table_destroy(t);
}

/* ---- table lifecycle -------------------------------------------------- */

static void create_destroy_recreate(void)
{
    /* Destroy returns the arenas to a clean state, so create works
     * again with the builtin rows and dense ids restarting after
     * them. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, 16u);
    sc_type_table_destroy(t);
    /* destroy is idempotent on a dead table */
    sc_type_table_destroy(t);

    t = sc_type_table_create();
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    SC_TEST_ASSERT(sc_type_get(t, (uint32_t)SC_TYPE_ID_INT) != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, (uint32_t)SC_TYPE_ID_INT)->size,
                          4u);
    id = 0u;
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, 16u);
    sc_type_table_destroy(t);
}

static void second_create_rejected(void)
{
    /* The header contract: only one live table; a second create while
     * live is rejected with NULL and the live table keeps working. */
    SC_TypeTable *first = sc_type_table_create();
    SC_TypeTable *second;
    uint32_t id = 0u;
    SC_TEST_ASSERT(first != NULL);
    second = sc_type_table_create();
    SC_TEST_ASSERT(second == NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(first), 15u);
    SC_TEST_ASSERT(sc_type_pointer(first, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(first), 16u);
    sc_type_table_destroy(first);
    /* after destroy a create succeeds again */
    second = sc_type_table_create();
    SC_TEST_ASSERT(second != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(second), 15u);
    sc_type_table_destroy(second);
}

static void destroy_null_and_dead_table(void)
{
    /* destroy(NULL) is the documented no operation; a destroy with no
     * live table is also safe, and the table can still be created. */
    SC_TypeTable *t;
    sc_type_table_destroy(NULL);
    t = sc_type_table_create();
    SC_TEST_ASSERT(t != NULL);
    sc_type_table_destroy(t);
    sc_type_table_destroy(t);
    t = sc_type_table_create();
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

/* ---- pointers --------------------------------------------------------- */

static void pointer_to_void(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t ptr = 0u;
    uint32_t other = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_VOID,
                                  SC_TYPE_QUAL_NONE, &ptr) == SC_OK);
    record = sc_type_get(t, ptr);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(record->base_type, SC_TYPE_ID_VOID);
    SC_TEST_ASSERT_EQ_U64(record->size, 8u);
    SC_TEST_ASSERT_EQ_U64(record->alignment, 8u);
    /* the pointer record is complete even though void is not */
    SC_TEST_ASSERT(sc_type_is_complete(t, ptr));
    /* the pointer is distinct from its pointee and from other pointees */
    SC_TEST_ASSERT_EQ_U64(ptr, 16u);
    SC_TEST_ASSERT(ptr != (uint32_t)SC_TYPE_ID_VOID);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &other) == SC_OK);
    SC_TEST_ASSERT(other != ptr);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 17u);
    sc_type_table_destroy(t);
}

static void pointer_to_incomplete_pointee(void)
{
    /* C23 permits pointers to void, to incomplete tags, and to
     * incomplete arrays; all such pointer records are complete. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t tag_id = 0u;
    uint32_t tag_ptr = 0u;
    uint32_t incomplete_array = 0u;
    uint32_t array_ptr = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, tag_id, SC_TYPE_QUAL_NONE,
                                  &tag_ptr) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, tag_ptr)->base_type, tag_id);
    SC_TEST_ASSERT(sc_type_is_complete(t, tag_ptr));
    SC_TEST_ASSERT(!sc_type_is_complete(t, tag_id));
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete_array) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, incomplete_array,
                                  SC_TYPE_QUAL_NONE, &array_ptr) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, array_ptr)->base_type,
                          incomplete_array);
    SC_TEST_ASSERT(sc_type_is_complete(t, array_ptr));
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 19u);
    sc_type_table_destroy(t);
}

static void pointer_chain_links(void)
{
    /* Pointers to distinct pointees are distinct records, and nesting
     * links through base_type. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t int_ptr = 0u;
    uint32_t double_ptr = 0u;
    uint32_t nested = 0u;
    uint32_t void_ptr = 0u;
    uint32_t void_ptr_ptr = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &int_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_DOUBLE,
                                  SC_TYPE_QUAL_NONE, &double_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, int_ptr, SC_TYPE_QUAL_NONE,
                                  &nested) == SC_OK);
    SC_TEST_ASSERT(int_ptr != double_ptr);
    SC_TEST_ASSERT(nested != int_ptr);
    SC_TEST_ASSERT(nested != double_ptr);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, nested)->base_type, int_ptr);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_VOID,
                                  SC_TYPE_QUAL_NONE, &void_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, void_ptr, SC_TYPE_QUAL_NONE,
                                  &void_ptr_ptr) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, void_ptr_ptr)->base_type,
                          void_ptr);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 20u);
    sc_type_table_destroy(t);
}

static void pointer_qualifier_semantics(void)
{
    /* Qualifiers apply to the pointer itself, so the pointer
     * constructor with qualifier bits and the qualified constructor
     * on an unqualified pointer are two routes to one record. A
     * pointer to a qualified pointee is a third, distinct record. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t plain_ptr = 0u;
    uint32_t const_ptr = 0u;
    uint32_t const_ptr_again = 0u;
    uint32_t const_int = 0u;
    uint32_t ptr_to_const_int = 0u;
    uint32_t restrict_ptr = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &plain_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_CONST, &const_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, plain_ptr, SC_TYPE_QUAL_CONST,
                                     &const_ptr_again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(const_ptr_again, const_ptr);
    SC_TEST_ASSERT(const_ptr != plain_ptr);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, const_ptr)->qualifiers,
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, const_ptr)->base_type,
                          SC_TYPE_ID_INT);
    /* pointer to const int: distinct from both records above */
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, const_int, SC_TYPE_QUAL_NONE,
                                  &ptr_to_const_int) == SC_OK);
    SC_TEST_ASSERT(ptr_to_const_int != plain_ptr);
    SC_TEST_ASSERT(ptr_to_const_int != const_ptr);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, ptr_to_const_int)->base_type,
                          const_int);
    /* restrict qualifies pointer records */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_RESTRICT,
                                  &restrict_ptr) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, restrict_ptr),
                          SC_TYPE_QUAL_RESTRICT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 20u);
    sc_type_table_destroy(t);
}

static void pointer_invalid_arguments(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(NULL, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, NULL) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_pointer(t, 0u, SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)sc_type_table_count(t) +
                                          1u,
                                  SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    /* unknown qualifier bits */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                   (uint16_t)0x0008u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    /* the table still interns after the rejections */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u);
    sc_type_table_destroy(t);
}

/* ---- arrays ----------------------------------------------------------- */

static void array_complete_geometry(void)
{
    /* Size is the checked product of count and element size;
     * alignment is the element alignment. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t int_array = 0u;
    uint32_t double_array = 0u;
    uint32_t char_array = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 10u,
                                 SC_TYPE_QUAL_NONE, &int_array) == SC_OK);
    record = sc_type_get(t, int_array);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_TYPE_ARRAY);
    SC_TEST_ASSERT_EQ_U64(record->base_type, SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->size, 40u);
    SC_TEST_ASSERT_EQ_U64(record->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, int_array), 10u);
    SC_TEST_ASSERT(sc_type_is_complete(t, int_array));

    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_DOUBLE, 3u,
                                 SC_TYPE_QUAL_NONE, &double_array) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, double_array)->size, 24u);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, double_array)->alignment, 8u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, double_array), 3u);

    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_CHAR, 7u,
                                 SC_TYPE_QUAL_NONE, &char_array) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, char_array)->size, 7u);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, char_array)->alignment, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, char_array), 7u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

static void array_incomplete_and_zero_length(void)
{
    /* A zero length array is a distinct complete record; only the
     * SC_TYPE_ARRAY_INCOMPLETE payload marks incompleteness. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t zero = 0u;
    uint32_t incomplete = 0u;
    const SC_Type *zero_record = NULL;
    const SC_Type *incomplete_record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 0u,
                                 SC_TYPE_QUAL_NONE, &zero) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete) == SC_OK);
    zero_record = sc_type_get(t, zero);
    incomplete_record = sc_type_get(t, incomplete);
    SC_TEST_ASSERT(zero_record != NULL);
    SC_TEST_ASSERT(incomplete_record != NULL);
    SC_TEST_ASSERT(zero != incomplete);
    /* both have size 0 and the element alignment */
    SC_TEST_ASSERT_EQ_U64(zero_record->size, 0u);
    SC_TEST_ASSERT_EQ_U64(incomplete_record->size, 0u);
    SC_TEST_ASSERT_EQ_U64(zero_record->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(incomplete_record->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, zero), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, incomplete),
                          (uint64_t)SC_TYPE_ARRAY_INCOMPLETE);
    SC_TEST_ASSERT(sc_type_is_complete(t, zero));
    SC_TEST_ASSERT(!sc_type_is_complete(t, incomplete));
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 17u);
    sc_type_table_destroy(t);
}

static void array_of_array_composite(void)
{
    /* An array whose element is a complete array is complete, with
     * the nested product as its size. An incomplete element is
     * rejected. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t inner = 0u;
    uint32_t outer = 0u;
    uint32_t const_int = 0u;
    uint32_t const_array = 0u;
    uint32_t incomplete = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 5u,
                                 SC_TYPE_QUAL_NONE, &inner) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, inner, 3u, SC_TYPE_QUAL_NONE,
                                 &outer) == SC_OK);
    record = sc_type_get(t, outer);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->size, 60u); /* 3 * 5 * 4 */
    SC_TEST_ASSERT_EQ_U64(record->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(record->base_type, inner);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, outer), 3u);
    SC_TEST_ASSERT(sc_type_is_complete(t, outer));
    SC_TEST_ASSERT(outer != inner);
    /* array of a qualified element */
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, const_int, 2u, SC_TYPE_QUAL_NONE,
                                 &const_array) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, const_array)->size, 8u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, const_array), 2u);
    /* array of an incomplete element is rejected */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, incomplete, 3u, SC_TYPE_QUAL_NONE,
                                 &outer) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 20u);
    sc_type_table_destroy(t);
}

static void array_size_overflow_rejected(void)
{
    /* The size product is checked against UINT32_MAX and rejected
     * with SC_OVERFLOW, never truncated. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    uint32_t boundary = 0u;
    uint64_t count_before = 0u;
    SC_TEST_ASSERT(t != NULL);
    count_before = sc_type_table_count(t);
    /* double is 8 bytes: 0x1FFFFFFF * 8 == 0xFFFFFFF8 still fits */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_DOUBLE,
                                 0x1FFFFFFFu, SC_TYPE_QUAL_NONE,
                                 &boundary) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, boundary)->size, 0xFFFFFFF8u);
    /* 0x20000000 * 8 == 2^32 is above UINT32_MAX */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_DOUBLE,
                                 0x20000000u, SC_TYPE_QUAL_NONE,
                                 &id) == SC_OVERFLOW);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_LLONG,
                                 0x80000000u, SC_TYPE_QUAL_NONE,
                                 &id) == SC_OVERFLOW);
    /* the rejections added no records */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), count_before + 1u);
    /* the table still works after an overflow rejection */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 2u,
                                 SC_TYPE_QUAL_NONE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, id)->size, 8u);
    sc_type_table_destroy(t);
}

static void array_invalid_elements_rejected(void)
{
    /* The element must exist, be complete, and not be a function. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t function_id = 0u;
    uint32_t tag_id = 0u;
    uint32_t incomplete = 0u;
    uint32_t id = 0u;
    uint32_t params[1] = { (uint32_t)SC_TYPE_ID_INT };
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    1u, &function_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete) == SC_OK);
    /* array of functions */
    SC_TEST_ASSERT(sc_type_array(t, function_id, 4u,
                                 SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    /* array of void (incomplete element) */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_VOID, 4u,
                                 SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    /* array of an incomplete tag */
    SC_TEST_ASSERT(sc_type_array(t, tag_id, 4u, SC_TYPE_QUAL_NONE,
                                 &id) == SC_INVALID_ARGUMENT);
    /* array of an incomplete array */
    SC_TEST_ASSERT(sc_type_array(t, incomplete, 4u, SC_TYPE_QUAL_NONE,
                                 &id) == SC_INVALID_ARGUMENT);
    /* missing element ids */
    SC_TEST_ASSERT(sc_type_array(t, 0u, 4u, SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)sc_type_table_count(t) +
                                          1u,
                                  4u, SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    /* NULL table and NULL id out */
    SC_TEST_ASSERT(sc_type_array(NULL, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 SC_TYPE_QUAL_NONE, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 SC_TYPE_QUAL_NONE, NULL) ==
                   SC_INVALID_ARGUMENT);
    /* only the two setup records were added */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

static void array_qualifiers_recorded(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t plain = 0u;
    uint32_t qualified = 0u;
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 SC_TYPE_QUAL_NONE, &plain) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 SC_TYPE_QUAL_CONST, &qualified) == SC_OK);
    SC_TEST_ASSERT(qualified != plain);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, qualified)->qualifiers,
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, qualified),
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, plain),
                          SC_TYPE_QUAL_NONE);
    /* restrict cannot qualify an array record */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 SC_TYPE_QUAL_RESTRICT, &id) ==
                   SC_INVALID_ARGUMENT);
    /* unknown qualifier bits */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 4u,
                                 (uint16_t)0x0008u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 17u);
    sc_type_table_destroy(t);
}

/* ---- functions -------------------------------------------------------- */

static void function_params_round_trip(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[3] = {
        (uint32_t)SC_TYPE_ID_INT,
        (uint32_t)SC_TYPE_ID_DOUBLE,
        (uint32_t)SC_TYPE_ID_CHAR,
    };
    uint32_t out[3] = { 0u, 0u, 0u };
    size_t count = 0u;
    uint32_t fid = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    3u, &fid) == SC_OK);
    record = sc_type_get(t, fid);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_TYPE_FUNCTION);
    SC_TEST_ASSERT_EQ_U64(record->base_type, SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(record->size, 0u);
    SC_TEST_ASSERT_EQ_U64(record->alignment, 1u);
    /* the caller buffer is a copy of the stored list */
    SC_TEST_ASSERT(sc_type_function_params(t, fid, out, 3u, &count) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(out[0u], SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(out[1u], SC_TYPE_ID_DOUBLE);
    SC_TEST_ASSERT_EQ_U64(out[2u], SC_TYPE_ID_CHAR);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u);
    sc_type_table_destroy(t);
}

static void function_void_param_normalized(void)
{
    /* A single void parameter is the C23 `f(void)` prototype and is
     * normalized to a zero parameter list. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[1] = { (uint32_t)SC_TYPE_ID_VOID };
    uint32_t void_fn = 0u;
    uint32_t empty_fn = 0u;
    uint32_t out[1] = { 0u };
    size_t count = 99u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    1u, &void_fn) == SC_OK);
    SC_TEST_ASSERT(sc_type_function_params(t, void_fn, out, 1u, &count) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 0u);
    /* the normalized record is the same one a NULL, 0 call interns */
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    0u, &empty_fn) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(empty_fn, void_fn);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u);
    sc_type_table_destroy(t);
}

static void function_intern_void_normalization(void)
{
    /* The full control entry point applies the same f(void)
     * normalization. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type descriptor = {
        .base_type = (uint32_t)SC_TYPE_ID_INT,
        .size = 0u,
        .alignment = 1u,
        .aux_id = 0u,
        .kind = (uint16_t)SC_TYPE_FUNCTION,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    uint32_t params[1] = { (uint32_t)SC_TYPE_ID_VOID };
    uint32_t via_void = 0u;
    uint32_t via_empty = 0u;
    size_t count = 99u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, params, 1u, 0u,
                                  &via_void) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    0u, &via_empty) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(via_void, via_empty);
    SC_TEST_ASSERT(sc_type_function_params(t, via_void, NULL, 0u,
                                            &count) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u);
    sc_type_table_destroy(t);
}

static void function_param_buffer_too_small(void)
{
    /* out_count is set first so a too small buffer is detectable, and
     * the call copies nothing in that case. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[3] = {
        (uint32_t)SC_TYPE_ID_INT,
        (uint32_t)SC_TYPE_ID_DOUBLE,
        (uint32_t)SC_TYPE_ID_CHAR,
    };
    uint32_t out[3] = { 0u, 0u, 0u };
    size_t count = 0u;
    uint32_t fid = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    3u, &fid) == SC_OK);
    SC_TEST_ASSERT(sc_type_function_params(t, fid, out, 2u, &count) ==
                   SC_LIMIT_EXCEEDED);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(out[0u], 0u);
    SC_TEST_ASSERT_EQ_U64(out[1u], 0u);
    SC_TEST_ASSERT_EQ_U64(out[2u], 0u);
    /* NULL buffer with capacity 0 still reports the count */
    count = 0u;
    SC_TEST_ASSERT(sc_type_function_params(t, fid, NULL, 0u, &count) ==
                   SC_LIMIT_EXCEEDED);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    /* a NULL buffer with nonzero capacity is rejected */
    SC_TEST_ASSERT(sc_type_function_params(t, fid, NULL, 2u, &count) ==
                   SC_INVALID_ARGUMENT);
    /* exact capacity succeeds */
    SC_TEST_ASSERT(sc_type_function_params(t, fid, out, 3u, &count) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(out[0u], SC_TYPE_ID_INT);
    sc_type_table_destroy(t);
}

static void function_eight_params(void)
{
    /* A list of eight parameters round trips exactly and reports its
     * count even when the buffer is one slot too small. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[8] = {
        (uint32_t)SC_TYPE_ID_BOOL, (uint32_t)SC_TYPE_ID_CHAR,
        (uint32_t)SC_TYPE_ID_SCHAR, (uint32_t)SC_TYPE_ID_UCHAR,
        (uint32_t)SC_TYPE_ID_SHORT, (uint32_t)SC_TYPE_ID_USHORT,
        (uint32_t)SC_TYPE_ID_INT, (uint32_t)SC_TYPE_ID_UINT,
    };
    uint32_t out[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    size_t count = 0u;
    uint32_t fid = 0u;
    size_t i;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_LONG, params,
                                    8u, &fid) == SC_OK);
    SC_TEST_ASSERT(sc_type_function_params(t, fid, out, 7u, &count) ==
                   SC_LIMIT_EXCEEDED);
    SC_TEST_ASSERT_EQ_U64(count, 8u);
    for (i = 0u; i < 8u; ++i) {
        SC_TEST_ASSERT_EQ_U64(out[i], 0u); /* untouched */
    }
    SC_TEST_ASSERT(sc_type_function_params(t, fid, out, 8u, &count) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 8u);
    for (i = 0u; i < 8u; ++i) {
        SC_TEST_ASSERT_EQ_U64(out[i], params[i]);
    }
    sc_type_table_destroy(t);
}

static void function_return_constraints(void)
{
    /* A function may not return an array or a function type; void
     * and pointer returns are fine. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[1] = { (uint32_t)SC_TYPE_ID_INT };
    uint32_t array_id = 0u;
    uint32_t function_id = 0u;
    uint32_t pointer_id = 0u;
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 3u,
                                 SC_TYPE_QUAL_NONE, &array_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    1u, &function_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &pointer_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, array_id, NULL, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, function_id, NULL, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* missing return ids */
    SC_TEST_ASSERT(sc_type_function(t, 0u, NULL, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)sc_type_table_count(t) +
                                          1u,
                                  NULL, 0u, &id) == SC_INVALID_ARGUMENT);
    /* NULL table and NULL id out */
    SC_TEST_ASSERT(sc_type_function(NULL, (uint32_t)SC_TYPE_ID_INT,
                                    NULL, 0u, &id) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    0u, NULL) == SC_INVALID_ARGUMENT);
    /* allowed returns */
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_VOID, NULL,
                                    0u, &id) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, pointer_id, NULL, 0u, &id) ==
                   SC_OK);
    /* only the setup records plus the two new ones exist */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 20u);
    sc_type_table_destroy(t);
}

static void function_param_kinds_rejected(void)
{
    /* Parameter lists must be adjusted: array, function, and void
     * outside the sole position are rejected, never approximated. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t array_id = 0u;
    uint32_t function_id = 0u;
    uint32_t id = 0u;
    uint32_t array_params[1] = { 0u };
    uint32_t function_params[1] = { 0u };
    uint32_t void_tail[2] = { (uint32_t)SC_TYPE_ID_INT,
                              (uint32_t)SC_TYPE_ID_VOID };
    uint32_t zero_tail[2] = { (uint32_t)SC_TYPE_ID_INT, 0u };
    uint32_t range_tail[2] = { (uint32_t)SC_TYPE_ID_INT, 4096u };
    uint32_t good[2] = { (uint32_t)SC_TYPE_ID_INT,
                         (uint32_t)SC_TYPE_ID_DOUBLE };
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 3u,
                                 SC_TYPE_QUAL_NONE, &array_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    0u, &function_id) == SC_OK);
    array_params[0u] = array_id;
    function_params[0u] = function_id;
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    array_params, 1u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    function_params, 1u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    void_tail, 2u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    zero_tail, 2u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    range_tail, 2u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* NULL buffer with a nonzero count */
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    2u, &id) == SC_INVALID_ARGUMENT);
    /* a well formed list still interns */
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, good,
                                    2u, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

static void function_params_on_non_function_rejected(void)
{
    /* Querying parameters of a non function id is a caller error and
     * returns SC_INVALID_ARGUMENT, as does a NULL out_count. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t out[4] = { 0u, 0u, 0u, 0u };
    size_t count = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function_params(t, (uint32_t)SC_TYPE_ID_INT,
                                           out, 4u, &count) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function_params(t, 0u, out, 4u, &count) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function_params(
                       t, (uint32_t)sc_type_table_count(t) + 1u, out, 4u,
                       &count) == SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function_params(NULL, (uint32_t)SC_TYPE_ID_INT,
                                           out, 4u, &count) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_function_params(t, (uint32_t)SC_TYPE_ID_INT,
                                           out, 4u, NULL) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

static void function_canonicalization(void)
{
    /* Same return and same parameter list (same order) share one
     * record; order and return type are part of the identity. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t list[2] = { (uint32_t)SC_TYPE_ID_CHAR,
                         (uint32_t)SC_TYPE_ID_DOUBLE };
    uint32_t reversed[2] = { (uint32_t)SC_TYPE_ID_DOUBLE,
                             (uint32_t)SC_TYPE_ID_CHAR };
    uint32_t first = 0u;
    uint32_t again = 0u;
    uint32_t other_order = 0u;
    uint32_t other_return = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, list,
                                    2u, &first) == SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, list,
                                    2u, &again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(again, first);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT,
                                    reversed, 2u, &other_order) == SC_OK);
    SC_TEST_ASSERT(other_order != first);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_LONG, list,
                                    2u, &other_return) == SC_OK);
    SC_TEST_ASSERT(other_return != first);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

/* ---- qualifiers -------------------------------------------------------- */

static void qualified_composition(void)
{
    /* Qualifier bits compose: const int, then const volatile int, and
     * the one step composition lands on the same record. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t const_int = 0u;
    uint32_t const_volatile = 0u;
    uint32_t one_step = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) ==
                   SC_OK);
    SC_TEST_ASSERT(const_int != (uint32_t)SC_TYPE_ID_INT);
    record = sc_type_get(t, const_int);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->qualifiers, SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_TYPE_INTEGER);
    SC_TEST_ASSERT_EQ_U64(record->size, 4u);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, const_int),
                          SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT(sc_type_qualified(t, const_int,
                                    SC_TYPE_QUAL_VOLATILE,
                                    &const_volatile) == SC_OK);
    SC_TEST_ASSERT(const_volatile != const_int);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, const_volatile)->qualifiers,
                          (uint64_t)SC_TYPE_QUAL_CONST |
                              (uint64_t)SC_TYPE_QUAL_VOLATILE);
    /* qualifying both bits at once lands on the same record */
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    (uint16_t)(SC_TYPE_QUAL_CONST |
                                               SC_TYPE_QUAL_VOLATILE),
                                    &one_step) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(one_step, const_volatile);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 17u);
    sc_type_table_destroy(t);
}

static void qualified_idempotent(void)
{
    /* Adding bits that are already present returns the same id, and
     * so does adding no bits at all. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t const_int = 0u;
    uint32_t again = 0u;
    uint32_t base = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, const_int, SC_TYPE_QUAL_CONST,
                                    &again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(again, const_int);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT, 0u,
                                    &base) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(base, SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u);
    sc_type_table_destroy(t);
}

static void qualified_unknown_bits_rejected(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    (uint16_t)0x0008u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    (uint16_t)0x8000u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

static void qualified_restrict_rules(void)
{
    /* restrict is a C23 pointer constraint: rejected on non pointer
     * records, accepted on pointer records, and composable there with
     * const. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type descriptor = {
        .base_type = 0u,
        .size = 4u,
        .alignment = 4u,
        .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
        .kind = (uint16_t)SC_TYPE_INTEGER,
        .qualifiers = SC_TYPE_QUAL_RESTRICT,
    };
    uint32_t tag_id = 0u;
    uint32_t int_ptr = 0u;
    uint32_t restrict_ptr = 0u;
    uint32_t composed = 0u;
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_RESTRICT, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(t, tag_id, SC_TYPE_QUAL_RESTRICT,
                                    &id) == SC_INVALID_ARGUMENT);
    /* the full control entry point rejects it too */
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* pointers accept restrict */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &int_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, int_ptr, SC_TYPE_QUAL_RESTRICT,
                                    &restrict_ptr) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, restrict_ptr),
                          SC_TYPE_QUAL_RESTRICT);
    SC_TEST_ASSERT(sc_type_qualified(t, restrict_ptr, SC_TYPE_QUAL_CONST,
                                    &composed) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, composed),
                          (uint64_t)SC_TYPE_QUAL_RESTRICT |
                              (uint64_t)SC_TYPE_QUAL_CONST);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 19u);
    sc_type_table_destroy(t);
}

static void qualified_invalid_base(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_qualified(NULL, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(t, 0u, SC_TYPE_QUAL_CONST, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)sc_type_table_count(t) +
                                          1u,
                                    SC_TYPE_QUAL_CONST, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, NULL) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

static void qualified_carries_side_payload(void)
{
    /* Requalification carries the base side payload: a const array
     * keeps its element count and geometry, a const function keeps
     * its parameter list. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t params[1] = { (uint32_t)SC_TYPE_ID_DOUBLE };
    uint32_t array_id = 0u;
    uint32_t const_array = 0u;
    uint32_t function_id = 0u;
    uint32_t const_function = 0u;
    uint32_t out[1] = { 0u };
    size_t count = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 10u,
                                 SC_TYPE_QUAL_NONE, &array_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, array_id, SC_TYPE_QUAL_CONST,
                                    &const_array) == SC_OK);
    SC_TEST_ASSERT(const_array != array_id);
    record = sc_type_get(t, const_array);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_TYPE_ARRAY);
    SC_TEST_ASSERT_EQ_U64(record->size, 40u);
    SC_TEST_ASSERT_EQ_U64(record->alignment, 4u);
    SC_TEST_ASSERT_EQ_U64(record->base_type, SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, const_array), 10u);
    SC_TEST_ASSERT(sc_type_is_complete(t, const_array));

    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    1u, &function_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, function_id, SC_TYPE_QUAL_CONST,
                                    &const_function) == SC_OK);
    SC_TEST_ASSERT(const_function != function_id);
    SC_TEST_ASSERT(sc_type_function_params(t, const_function, out, 1u,
                                            &count) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(out[0u], SC_TYPE_ID_DOUBLE);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 19u);
    sc_type_table_destroy(t);
}

/* ---- tags ------------------------------------------------------------- */

static void tag_records_incomplete(void)
{
    /* A tag declaration interns the incomplete record: base 0,
     * size 0, alignment 0, and never complete before M8. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t struct_id = 0u;
    uint32_t union_id = 0u;
    uint32_t enum_id = 0u;
    const SC_Type *record = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &struct_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_UNION, &union_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_ENUM, &enum_id) == SC_OK);
    /* the three kinds are three distinct records */
    SC_TEST_ASSERT(struct_id != union_id);
    SC_TEST_ASSERT(struct_id != enum_id);
    SC_TEST_ASSERT(union_id != enum_id);
    record = sc_type_get(t, struct_id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->kind == (uint16_t)SC_TYPE_STRUCT);
    SC_TEST_ASSERT_EQ_U64(record->base_type, 0u);
    SC_TEST_ASSERT_EQ_U64(record->size, 0u);
    SC_TEST_ASSERT_EQ_U64(record->alignment, 0u);
    SC_TEST_ASSERT_EQ_U64(record->aux_id, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, union_id)->kind, SC_TYPE_UNION);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, enum_id)->kind, SC_TYPE_ENUM);
    /* all tag records are incomplete */
    SC_TEST_ASSERT(!sc_type_is_complete(t, struct_id));
    SC_TEST_ASSERT(!sc_type_is_complete(t, union_id));
    SC_TEST_ASSERT(!sc_type_is_complete(t, enum_id));
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

static void tag_canonicalization(void)
{
    /* All tag records of one kind share one canonical record: tag
     * identity lives in the symbol table, not in the descriptor. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t first = 0u;
    uint32_t second = 0u;
    uint32_t third = 0u;
    uint32_t union_id = 0u;
    uint32_t enum_id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &first) == SC_OK);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &second) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(second, first);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &third) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(third, first);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_UNION, &union_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_ENUM, &enum_id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 18u);
    sc_type_table_destroy(t);
}

static void tag_invalid_kind_rejected(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_VOID, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_INTEGER, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_POINTER, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_ARRAY, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_FUNCTION, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(NULL, SC_TYPE_STRUCT, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, NULL) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

/* ---- predicates and accessors ----------------------------------------- */

static void is_complete_truth_table(void)
{
    /* Completeness per the implemented kinds: void, incomplete
     * arrays, and incomplete tag records are incomplete; every other
     * interned record is complete; an invalid id is incomplete. */
    SC_TypeTable *t = sc_type_table_create();
    struct {
        uint32_t id;
        bool complete;
    } rows[10];
    size_t used = 0u;
    uint32_t tag_id = 0u;
    uint32_t void_ptr = 0u;
    uint32_t tag_ptr = 0u;
    uint32_t complete_array = 0u;
    uint32_t zero_array = 0u;
    uint32_t incomplete_array = 0u;
    uint32_t function_id = 0u;
    uint32_t const_int = 0u;
    uint32_t i;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_tag(t, SC_TYPE_STRUCT, &tag_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_VOID,
                                  SC_TYPE_QUAL_NONE, &void_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_pointer(t, tag_id, SC_TYPE_QUAL_NONE,
                                  &tag_ptr) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 10u,
                                 SC_TYPE_QUAL_NONE, &complete_array) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 0u,
                                 SC_TYPE_QUAL_NONE, &zero_array) == SC_OK);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete_array) ==
                   SC_OK);
    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, NULL,
                                    0u, &function_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) ==
                   SC_OK);

    rows[used].id = (uint32_t)SC_TYPE_ID_VOID;
    rows[used].complete = false;
    ++used;
    rows[used].id = void_ptr;
    rows[used].complete = true;
    ++used;
    rows[used].id = tag_ptr;
    rows[used].complete = true;
    ++used;
    rows[used].id = complete_array;
    rows[used].complete = true;
    ++used;
    rows[used].id = zero_array;
    rows[used].complete = true;
    ++used;
    rows[used].id = incomplete_array;
    rows[used].complete = false;
    ++used;
    rows[used].id = tag_id;
    rows[used].complete = false;
    ++used;
    rows[used].id = function_id;
    rows[used].complete = true;
    ++used;
    rows[used].id = const_int;
    rows[used].complete = true;
    ++used;
    rows[used].id = 0u;
    rows[used].complete = false;
    ++used;

    for (i = 0u; i < (uint32_t)used; ++i) {
        if (rows[i].complete) {
            SC_TEST_ASSERT(sc_type_is_complete(t, rows[i].id));
        } else {
            SC_TEST_ASSERT(!sc_type_is_complete(t, rows[i].id));
        }
    }
    /* an out of range id is incomplete (conservative) */
    SC_TEST_ASSERT(!sc_type_is_complete(t, (uint32_t)used + 1000u));
    /* every builtin scalar except void is complete */
    for (i = (uint32_t)SC_TYPE_ID_BOOL;
         i <= (uint32_t)SC_TYPE_ID_BUILTIN_LAST; ++i) {
        SC_TEST_ASSERT(sc_type_is_complete(t, i));
    }
    sc_type_table_destroy(t);
}

static void get_invalid_ids_return_null(void)
{
    SC_TypeTable *t = sc_type_table_create();
    uint32_t pointer_id = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_get(t, 0u) == NULL);
    SC_TEST_ASSERT(sc_type_get(t, (uint32_t)sc_type_table_count(t) + 1u) ==
                   NULL);
    SC_TEST_ASSERT(sc_type_get(t, 1u) != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, 1u)->kind, SC_TYPE_VOID);
    /* a constructed id resolves; one past it does not */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &pointer_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_get(t, pointer_id) != NULL);
    SC_TEST_ASSERT(sc_type_get(t, pointer_id + 1u) == NULL);
    sc_type_table_destroy(t);
}

static void qualifiers_accessor_invalid_ids(void)
{
    /* Invalid ids return SC_TYPE_QUAL_NONE per the header. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t const_int = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, 0u),
                          SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(
                              t, (uint32_t)sc_type_table_count(t) + 1u),
                          SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, (uint32_t)SC_TYPE_ID_INT),
                          SC_TYPE_QUAL_NONE);
    SC_TEST_ASSERT(sc_type_qualified(t, (uint32_t)SC_TYPE_ID_INT,
                                    SC_TYPE_QUAL_CONST, &const_int) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_type_qualifiers(t, const_int),
                          SC_TYPE_QUAL_CONST);
    sc_type_table_destroy(t);
}

/* ---- abort contract ---------------------------------------------------- */

static void array_elements_non_array_fatals(void)
{
    /* sc_type_array_elements aborts the contract for a non array id;
     * the defensive path emits a fatal diagnostic and returns 0, so
     * the counting sink observes each violation while valid calls
     * stay silent. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t array_id = 0u;
    uint32_t before = test_diag_errors;
    uint32_t value = 0u;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 6u,
                                 SC_TYPE_QUAL_NONE, &array_id) == SC_OK);
    /* constructors do not diagnose */
    SC_TEST_ASSERT(test_diag_errors == before);

    /* non array id */
    before = test_diag_errors;
    value = sc_type_array_elements(t, (uint32_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(value, 0u);
    SC_TEST_ASSERT(test_diag_errors > before);

    /* id 0 */
    before = test_diag_errors;
    value = sc_type_array_elements(t, 0u);
    SC_TEST_ASSERT_EQ_U64(value, 0u);
    SC_TEST_ASSERT(test_diag_errors > before);

    /* out of range id */
    before = test_diag_errors;
    value = sc_type_array_elements(
        t, (uint32_t)sc_type_table_count(t) + 100u);
    SC_TEST_ASSERT_EQ_U64(value, 0u);
    SC_TEST_ASSERT(test_diag_errors > before);

    /* the valid call still works and stays silent */
    before = test_diag_errors;
    value = sc_type_array_elements(t, array_id);
    SC_TEST_ASSERT_EQ_U64(value, 6u);
    SC_TEST_ASSERT(test_diag_errors == before);
    sc_type_table_destroy(t);
}

/* ---- growth ------------------------------------------------------------- */

static void growth_three_rehashes_relookup(void)
{
    /* 120 distinct arrays of int (element counts 0 to 119) plus the
     * 15 builtin rows make 135 records and force the rehashes at the
     * 24th, 48th, and 96th records (32 to 64 to 128 to 256 buckets)
     * plus several side table doublings. Every id is then relooked up
     * by reinterning the descriptor. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t ids[120];
    uint32_t again = 0u;
    uint32_t i;
    uint32_t before_errors = test_diag_errors;
    SC_TEST_ASSERT(t != NULL);
    for (i = 0u; i < 120u; ++i) {
        SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, i,
                                    SC_TYPE_QUAL_NONE, &ids[i]) ==
                       SC_OK);
        /* ids are dense: records append in insertion order */
        SC_TEST_ASSERT_EQ_U64(ids[i], 16u + i);
        SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 16u + i);
    }
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 135u);
    /* relookup: every descriptor reinterns to the same id */
    for (i = 0u; i < 120u; ++i) {
        SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, i,
                                    SC_TYPE_QUAL_NONE, &again) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(again, ids[i]);
        SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, ids[i]), i);
        SC_TEST_ASSERT_EQ_U64(sc_type_get(t, ids[i])->size,
                              (uint64_t)i * 4u);
    }
    /* the relookup added nothing */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 135u);
    /* records interned before each rehash keep their payloads */
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, ids[7u]), 7u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, ids[8u]), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, ids[32u]), 32u);
    SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(t, ids[80u]), 80u);
    /* growth never diagnoses */
    SC_TEST_ASSERT(test_diag_errors == before_errors);
    sc_type_table_destroy(t);
}

static void growth_pointer_chain(void)
{
    /* 48 nested pointer records (63 records with the builtins) cross
     * the 24th and 48th record growth points: two rehashes with a
     * non array kind. The chain links stay correct afterwards. */
    SC_TypeTable *t = sc_type_table_create();
    uint32_t level[48];
    uint32_t again = 0u;
    uint32_t k;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &level[0u]) ==
                   SC_OK);
    for (k = 1u; k < 48u; ++k) {
        SC_TEST_ASSERT(sc_type_pointer(t, level[k - 1u],
                                      SC_TYPE_QUAL_NONE, &level[k]) ==
                       SC_OK);
        SC_TEST_ASSERT_EQ_U64(level[k], 16u + k);
    }
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 63u);
    /* chain links: each record points at the previous level */
    SC_TEST_ASSERT_EQ_U64(sc_type_get(t, level[0u])->base_type,
                          SC_TYPE_ID_INT);
    for (k = 1u; k < 48u; ++k) {
        SC_TEST_ASSERT_EQ_U64(sc_type_get(t, level[k])->base_type,
                              level[k - 1u]);
    }
    /* relookup after the rehashes returns the same ids */
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(again, level[0u]);
    for (k = 1u; k < 48u; ++k) {
        SC_TEST_ASSERT(sc_type_pointer(t, level[k - 1u],
                                      SC_TYPE_QUAL_NONE, &again) ==
                       SC_OK);
        SC_TEST_ASSERT_EQ_U64(again, level[k]);
    }
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 63u);
    sc_type_table_destroy(t);
}

/* ---- full control intern ----------------------------------------------- */

static void intern_duplicate_descriptors(void)
{
    /* The full control entry point canonicalizes: the same descriptor
     * and side payload return the existing id and add nothing. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type pointer_descriptor = {
        .base_type = (uint32_t)SC_TYPE_ID_INT,
        .size = 8u,
        .alignment = 8u,
        .aux_id = 0u,
        .kind = (uint16_t)SC_TYPE_POINTER,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    SC_Type array_descriptor = {
        .base_type = (uint32_t)SC_TYPE_ID_INT,
        .size = 40u,
        .alignment = 4u,
        .aux_id = 0u, /* ignored for ARRAY: the table assigns it */
        .kind = (uint16_t)SC_TYPE_ARRAY,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    uint32_t params[2] = { (uint32_t)SC_TYPE_ID_CHAR,
                           (uint32_t)SC_TYPE_ID_DOUBLE };
    uint32_t pointer_id = 0u;
    uint32_t array_id = 0u;
    uint32_t incomplete_id = 0u;
    uint32_t function_id = 0u;
    uint32_t id = 0u;
    const SC_Type *stored = NULL;
    SC_TEST_ASSERT(t != NULL);
    SC_TEST_ASSERT(sc_type_pointer(t, (uint32_t)SC_TYPE_ID_INT,
                                  SC_TYPE_QUAL_NONE, &pointer_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_intern(t, &pointer_descriptor, NULL, 0u, 0u,
                                  &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, pointer_id);

    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT, 10u,
                                 SC_TYPE_QUAL_NONE, &array_id) == SC_OK);
    SC_TEST_ASSERT(sc_type_intern(t, &array_descriptor, NULL, 0u, 10u,
                                  &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, array_id);
    /* reinterning the stored array record with its payload matches */
    stored = sc_type_get(t, array_id);
    SC_TEST_ASSERT(stored != NULL);
    SC_TEST_ASSERT(sc_type_intern(t, stored, NULL, 0u, 10u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, array_id);
    /* the incomplete array descriptor with the incomplete payload */
    SC_TEST_ASSERT(sc_type_array(t, (uint32_t)SC_TYPE_ID_INT,
                                 SC_TYPE_ARRAY_INCOMPLETE,
                                 SC_TYPE_QUAL_NONE, &incomplete_id) ==
                   SC_OK);
    array_descriptor.size = 0u;
    SC_TEST_ASSERT(sc_type_intern(t, &array_descriptor, NULL, 0u,
                                  SC_TYPE_ARRAY_INCOMPLETE, &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, incomplete_id);

    SC_TEST_ASSERT(sc_type_function(t, (uint32_t)SC_TYPE_ID_INT, params,
                                    2u, &function_id) == SC_OK);
    stored = sc_type_get(t, function_id);
    SC_TEST_ASSERT(stored != NULL);
    SC_TEST_ASSERT(sc_type_intern(t, stored, params, 2u, 0u, &id) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, function_id);
    /* four distinct records were added, nothing more */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 19u);
    sc_type_table_destroy(t);
}

static void intern_invalid_descriptors_rejected(void)
{
    /* The full control validator rejects every field role violation
     * with SC_INVALID_ARGUMENT and adds no records. */
    SC_TypeTable *t = sc_type_table_create();
    SC_Type descriptor = {
        .base_type = 0u,
        .size = 0u,
        .alignment = 1u,
        .aux_id = 0u,
        .kind = (uint16_t)SC_TYPE_VOID,
        .qualifiers = SC_TYPE_QUAL_NONE,
    };
    uint32_t id = 0u;
    SC_TEST_ASSERT(t != NULL);
    /* kind outside SC_TypeKind */
    descriptor.kind = (uint16_t)SC_TYPE_ENUM + 1u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    descriptor.kind = (uint16_t)SC_TYPE_VOID;
    /* unknown qualifier bits on a scalar */
    descriptor.qualifiers = (uint16_t)0x0008u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    descriptor.qualifiers = SC_TYPE_QUAL_NONE;
    /* void with a nonzero size */
    descriptor.size = 4u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* bool with the wrong size */
    descriptor.size = 2u;
    descriptor.kind = (uint16_t)SC_TYPE_BOOL;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* char with an invalid sign code */
    descriptor.size = 1u;
    descriptor.alignment = 1u;
    descriptor.kind = (uint16_t)SC_TYPE_CHAR;
    descriptor.aux_id = 3u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* integer with a size outside 2, 4, 8 */
    descriptor.aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED;
    descriptor.kind = (uint16_t)SC_TYPE_INTEGER;
    descriptor.size = 3u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* integer alignment must equal the size */
    descriptor.size = 8u;
    descriptor.alignment = 4u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* float with a nonzero aux */
    descriptor.size = 4u;
    descriptor.alignment = 4u;
    descriptor.kind = (uint16_t)SC_TYPE_FLOAT;
    descriptor.aux_id = 1u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* float size outside 4 and 8 */
    descriptor.size = 2u;
    descriptor.alignment = 2u;
    descriptor.aux_id = 0u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* pointer with the wrong size */
    descriptor.size = 4u;
    descriptor.alignment = 4u;
    descriptor.kind = (uint16_t)SC_TYPE_POINTER;
    descriptor.base_type = (uint32_t)SC_TYPE_ID_INT;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* pointer to a missing base */
    descriptor.size = 8u;
    descriptor.alignment = 8u;
    descriptor.base_type = 0u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* struct with a nonzero size */
    descriptor.base_type = 0u;
    descriptor.size = 4u;
    descriptor.alignment = 0u;
    descriptor.kind = (uint16_t)SC_TYPE_STRUCT;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* array whose declared size disagrees with the product */
    descriptor.kind = (uint16_t)SC_TYPE_ARRAY;
    descriptor.base_type = (uint32_t)SC_TYPE_ID_INT;
    descriptor.size = 41u; /* 10 * 4 is 40 */
    descriptor.alignment = 4u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 10u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* array whose declared alignment disagrees with the element */
    descriptor.size = 40u;
    descriptor.alignment = 2u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 10u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* function with a missing return id */
    descriptor.kind = (uint16_t)SC_TYPE_FUNCTION;
    descriptor.base_type = 0u;
    descriptor.size = 0u;
    descriptor.alignment = 1u;
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    /* null arguments */
    SC_TEST_ASSERT(sc_type_intern(NULL, &descriptor, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_intern(t, NULL, NULL, 0u, 0u, &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_type_intern(t, &descriptor, NULL, 0u, 0u, NULL) ==
                   SC_INVALID_ARGUMENT);
    /* no record was added by any rejection */
    SC_TEST_ASSERT_EQ_U64(sc_type_table_count(t), 15u);
    sc_type_table_destroy(t);
}

/* ---- suite ------------------------------------------------------------ */

const SC_Test sc_type_test_table[] = {
    { "type/suite_setup", type_suite_setup },
    { "type/builtin_ids_and_geometry", builtin_ids_and_geometry },
    { "type/builtin_char_rows_distinct", builtin_char_rows_distinct },
    { "type/builtin_record_round_trip", builtin_record_round_trip },
    { "type/integer_sign_rows_via_full_control",
      integer_sign_rows_via_full_control },
    { "type/create_destroy_recreate", create_destroy_recreate },
    { "type/second_create_rejected", second_create_rejected },
    { "type/destroy_null_and_dead_table", destroy_null_and_dead_table },
    { "type/pointer_to_void", pointer_to_void },
    { "type/pointer_to_incomplete_pointee",
      pointer_to_incomplete_pointee },
    { "type/pointer_chain_links", pointer_chain_links },
    { "type/pointer_qualifier_semantics", pointer_qualifier_semantics },
    { "type/pointer_invalid_arguments", pointer_invalid_arguments },
    { "type/array_complete_geometry", array_complete_geometry },
    { "type/array_incomplete_and_zero_length",
      array_incomplete_and_zero_length },
    { "type/array_of_array_composite", array_of_array_composite },
    { "type/array_size_overflow_rejected", array_size_overflow_rejected },
    { "type/array_invalid_elements_rejected",
      array_invalid_elements_rejected },
    { "type/array_qualifiers_recorded", array_qualifiers_recorded },
    { "type/function_params_round_trip", function_params_round_trip },
    { "type/function_void_param_normalized",
      function_void_param_normalized },
    { "type/function_intern_void_normalization",
      function_intern_void_normalization },
    { "type/function_param_buffer_too_small",
      function_param_buffer_too_small },
    { "type/function_eight_params", function_eight_params },
    { "type/function_return_constraints", function_return_constraints },
    { "type/function_param_kinds_rejected",
      function_param_kinds_rejected },
    { "type/function_params_on_non_function_rejected",
      function_params_on_non_function_rejected },
    { "type/function_canonicalization", function_canonicalization },
    { "type/qualified_composition", qualified_composition },
    { "type/qualified_idempotent", qualified_idempotent },
    { "type/qualified_unknown_bits_rejected",
      qualified_unknown_bits_rejected },
    { "type/qualified_restrict_rules", qualified_restrict_rules },
    { "type/qualified_invalid_base", qualified_invalid_base },
    { "type/qualified_carries_side_payload",
      qualified_carries_side_payload },
    { "type/tag_records_incomplete", tag_records_incomplete },
    { "type/tag_canonicalization", tag_canonicalization },
    { "type/tag_invalid_kind_rejected", tag_invalid_kind_rejected },
    { "type/is_complete_truth_table", is_complete_truth_table },
    { "type/get_invalid_ids_return_null", get_invalid_ids_return_null },
    { "type/qualifiers_accessor_invalid_ids",
      qualifiers_accessor_invalid_ids },
    { "type/array_elements_non_array_fatals",
      array_elements_non_array_fatals },
    { "type/growth_three_rehashes_relookup",
      growth_three_rehashes_relookup },
    { "type/growth_pointer_chain", growth_pointer_chain },
    { "type/intern_duplicate_descriptors", intern_duplicate_descriptors },
    { "type/intern_invalid_descriptors_rejected",
      intern_invalid_descriptors_rejected },
};

const size_t sc_type_test_table_count =
    sizeof(sc_type_test_table) / sizeof(sc_type_test_table[0]);
