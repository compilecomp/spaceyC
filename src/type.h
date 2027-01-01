#ifndef SPACEYC_TYPE_H
#define SPACEYC_TYPE_H

#include "scstd/base.h"

/*
 * Type descriptors (design section 3.4).
 *
 * Types are semantic metadata, not syntax nodes. The table stores one
 * canonical SC_Type record per distinct type; two C compatible types
 * that the implementation represents identically share one record and
 * therefore one stable id. Canonicalization never changes C
 * compatibility rules: it only removes duplicate descriptors.
 *
 * Side payloads (array element counts, function parameter lists) live
 * in translation unit lifetime side tables owned by this table. No
 * per expression storage is created here.
 *
 * Module boundary (design section 3.2): this module owns type
 * descriptors, type identity, and compatibility of representations.
 * It emits no diagnostics; every rejected input returns a status.
 * The parser diagnoses. Storage: static singleton state in type.c,
 * arena owned, create and destroy only (codebase pattern documented
 * in src/interner.c).
 *
 * Lifetime: one table per translation unit. Records are never
 * deleted; ids remain valid until sc_type_table_destroy.
 */

/* Type kinds (design section 3.4). */
typedef enum {
    SC_TYPE_VOID = 0,
    SC_TYPE_BOOL,
    SC_TYPE_CHAR,
    SC_TYPE_INTEGER,
    SC_TYPE_FLOAT,
    SC_TYPE_POINTER,
    SC_TYPE_ARRAY,
    SC_TYPE_FUNCTION,
    SC_TYPE_STRUCT,
    SC_TYPE_UNION,
    SC_TYPE_ENUM
} SC_TypeKind;

/*
 * Qualifier bits. C23 qualifier effects are the parser's business;
 * these bits record which qualifiers a descriptor carries so that
 * `const int` and `int` are distinct records.
 */
#define SC_TYPE_QUAL_NONE     ((uint16_t)0u)
#define SC_TYPE_QUAL_CONST    ((uint16_t)1u << 0)
#define SC_TYPE_QUAL_VOLATILE ((uint16_t)1u << 1)
#define SC_TYPE_QUAL_RESTRICT ((uint16_t)1u << 2)
#define SC_TYPE_QUAL_KNOWN_MASK \
    ((uint16_t)(SC_TYPE_QUAL_CONST | SC_TYPE_QUAL_VOLATILE | \
                SC_TYPE_QUAL_RESTRICT))

/*
 * Canonical record (design section 3.4). Field roles by kind:
 *
 * VOID        base 0, size 0, alignment 1, aux 0.
 * BOOL        base 0, size 1, alignment 1, aux 0.
 * CHAR        base 0, size 1, alignment 1, aux is the sign code.
 * INTEGER     base 0, size 2 4 or 8, alignment equal to size,
 *             aux is the sign code.
 * FLOAT       base 0, size 4 or 8, alignment equal to size, aux 0.
 *             `long double` is unsupported in spaceyc0 and is never
 *             interned here.
 * POINTER     base is the pointee id, size 8, alignment 8 (LP64,
 *             design section 1.3), aux 0. Pointee may be incomplete
 *             or void; C23 permits both.
 * ARRAY       base is the element id, size is the checked product of
 *             element count and element size while complete and 0
 *             while incomplete, alignment is the element alignment,
 *             aux is the side table index of the element count.
 * FUNCTION    base is the return id, size 0, alignment 1, aux is the
 *             side table index of the parameter list.
 * STRUCT
 * UNION
 * ENUM        base 0, size 0, alignment 0, aux 0: the incomplete
 *             record interned when a tag is declared. Completion,
 *             members, and enumerators arrive with milestone M8.
 *
 * The struct layout is fixed by design section 3.4 and is asserted
 * in type.c.
 */
typedef struct {
    uint32_t base_type;
    uint32_t size;
    uint32_t alignment;
    uint32_t aux_id;
    uint16_t kind;
    uint16_t qualifiers;
} SC_Type;

/*
 * Sign codes stored in aux_id for CHAR and INTEGER rows. Plain char,
 * signed char, and unsigned char are three distinct C types, so they
 * are three distinct records even though all have size 1.
 *
 * INTEGER rows additionally carry the long long rank bit in aux_id
 * (src/type.c: 0 marks the size's primary rank, bit 2 marks the long
 * long rank, because long and long long share size 8 on LP64 and the
 * rank must stay recoverable from the record). Consumers read the
 * sign through SC_TYPE_AUX_SIGN_MASK; CHAR aux stays the plain sign
 * code.
 */
#define SC_TYPE_AUX_SIGN_MASK   ((uint32_t)3u)
#define SC_TYPE_AUX_RANK_LLONG  ((uint32_t)1u << 2)
typedef enum {
    SC_TYPE_SIGN_SIGNED = 0,
    SC_TYPE_SIGN_UNSIGNED,
    SC_TYPE_SIGN_CHAR_PLAIN
} SC_TypeSign;

/*
 * Array side payload. element_count is the declared element count.
 * SC_TYPE_ARRAY_INCOMPLETE marks an array of unknown length
 * (`int x[]`). A zero length is a distinct complete record.
 */
#define SC_TYPE_ARRAY_INCOMPLETE UINT32_MAX

/*
 * Builtin scalar ids (design section 1.3 LP64 data model). These
 * records are interned by sc_type_table_create in the order below,
 * so the constants are stable ids, not enum tags. Every supported
 * scalar type of the initial data model is present. `long double`
 * has no id because it is unsupported and must be diagnosed by the
 * parser before reaching this table.
 */
typedef enum {
    SC_TYPE_ID_NONE = 0,
    SC_TYPE_ID_VOID = 1,
    SC_TYPE_ID_BOOL,
    SC_TYPE_ID_CHAR,
    SC_TYPE_ID_SCHAR,
    SC_TYPE_ID_UCHAR,
    SC_TYPE_ID_SHORT,
    SC_TYPE_ID_USHORT,
    SC_TYPE_ID_INT,
    SC_TYPE_ID_UINT,
    SC_TYPE_ID_LONG,
    SC_TYPE_ID_ULONG,
    SC_TYPE_ID_LLONG,
    SC_TYPE_ID_ULLONG,
    SC_TYPE_ID_FLOAT,
    SC_TYPE_ID_DOUBLE,
    SC_TYPE_ID_BUILTIN_LAST = SC_TYPE_ID_DOUBLE
} SC_BuiltinTypeId;

typedef struct SC_TypeTable SC_TypeTable;

/*
 * Creates the singleton table with all builtin records interned.
 * Returns NULL only when an internal arena cannot be initialized.
 * Only one table may be live at a time; a second create while the
 * singleton exists is rejected with NULL (caller error, tested).
 */
SC_TypeTable *sc_type_table_create(void);

/* Releases every arena. A NULL table is a no operation. */
void sc_type_table_destroy(SC_TypeTable *table);

/*
 * Interns a pointer to base_id. base_id must exist; the pointee may
 * be void or incomplete. Qualifiers apply to the pointer itself.
 */
SC_Status sc_type_pointer(SC_TypeTable *table, uint32_t base_id,
                          uint16_t qualifiers, uint32_t *id);

/*
 * Interns an array of element_id with the given element count, or an
 * incomplete array when element_count is SC_TYPE_ARRAY_INCOMPLETE.
 * The element type must exist, be complete, and not be a function.
 * The stored size is the checked product of count and element size;
 * a product that exceeds UINT32_MAX is rejected with SC_OVERFLOW and
 * is never truncated.
 */
SC_Status sc_type_array(SC_TypeTable *table, uint32_t element_id,
                        uint32_t element_count, uint16_t qualifiers,
                        uint32_t *id);

/*
 * Interns a function type. return_id must exist and must not be an
 * array or function type (C23 constraint). param_ids may be NULL
 * only when param_count is 0. A single void parameter is normalized
 * to a zero parameter list, matching C23 prototype semantics for
 * `f(void)`. The parameter list is copied into table storage; the
 * caller buffer is borrowed for the call only.
 */
SC_Status sc_type_function(SC_TypeTable *table, uint32_t return_id,
                           const uint32_t *param_ids,
                           size_t param_count, uint32_t *id);

/*
 * Interns the incomplete record for a tag declaration. kind must be
 * SC_TYPE_STRUCT, SC_TYPE_UNION, or SC_TYPE_ENUM. Completion arrives
 * with milestone M8; until then these records are incomplete.
 */
SC_Status sc_type_tag(SC_TypeTable *table, SC_TypeKind kind,
                      uint32_t *id);

/*
 * Reinterns base_id with qualifier bits added. Unknown bits are
 * rejected. Adding bits that are already present returns the same
 * id. Qualifying an SC_TYPE_QUAL_RESTRICT carrying record is
 * rejected unless the base is a pointer (C23 constraint).
 */
SC_Status sc_type_qualified(SC_TypeTable *table, uint32_t base_id,
                            uint16_t qualifiers_to_add, uint32_t *id);

/*
 * Full control entry point used by the constructors above and by
 * tests. Validates the descriptor against the field roles documented
 * at SC_Type and interns it. param_ids and element_count supply the
 * side payload when the kind needs one; they are ignored otherwise.
 * A record identical in every field and side payload to an existing
 * record returns the existing id.
 */
SC_Status sc_type_intern(SC_TypeTable *table, const SC_Type *record,
                         const uint32_t *param_ids, size_t param_count,
                         uint32_t element_count, uint32_t *id);

/*
 * Returns the record for an id, or NULL when the id is 0 or out of
 * range (caller error; test builds assert).
 */
const SC_Type *sc_type_get(const SC_TypeTable *table, uint32_t id);

/*
 * Copies the parameter list of a function record into the caller
 * buffer. capacity is an element count. Sets *out_count first so a
 * too small buffer can be detected; when the buffer is too small the
 * call fails with SC_LIMIT_EXCEEDED and copies nothing.
 */
SC_Status sc_type_function_params(const SC_TypeTable *table,
                                  uint32_t id, uint32_t *out_ids,
                                  size_t capacity, size_t *out_count);

/*
 * Returns the element count of an array record, or
 * SC_TYPE_ARRAY_INCOMPLETE for an incomplete array. Caller error for
 * a non array id aborts the contract; test builds assert.
 */
uint32_t sc_type_array_elements(const SC_TypeTable *table, uint32_t id);

/* Qualifier bits of a record. Invalid ids return SC_TYPE_QUAL_NONE. */
uint16_t sc_type_qualifiers(const SC_TypeTable *table, uint32_t id);

/*
 * Completeness per the implemented kinds: void, incomplete arrays,
 * and incomplete tag records are incomplete; every other interned
 * record is complete. An invalid id is incomplete (conservative).
 */
bool sc_type_is_complete(const SC_TypeTable *table, uint32_t id);

/*
 * C23 6.2.7 type compatibility for the implemented kinds (M4
 * contract extension, recorded in plan.md): two ids are compatible
 * when their records are equal in kind, qualifiers, and underlying
 * scalars; pointers are compatible when their pointees are
 * compatible (pointee qualifiers are part of the comparison per
 * C23 6.7.7); arrays are compatible when their element types are
 * compatible and either both counts are known and equal or one count
 * is unknown; functions are compatible when their return types are
 * compatible and their parameter lists agree pairwise (a
 * zero parameter list and a lone void parameter list are the same
 * prototype per this table's normalization). Incomplete tag records
 * are compatible only with the same record id. Invalid ids are
 * compatible with nothing.
 */
bool sc_type_compatible(const SC_TypeTable *table, uint32_t a,
                        uint32_t b);

/* Number of interned records, builtins included. */
size_t sc_type_table_count(const SC_TypeTable *table);

/*
 * Returns the live singleton table handle, or NULL when no table is
 * live.
 *
 * Contract extension recorded for milestone M4: the frozen
 * sc_declarator_apply signature has no table parameter, yet the
 * declarator applier constructs types through this table (the
 * declarator.h resource taxonomy names table rejections). A pure
 * accessor is the minimal surface: create still rejects a second
 * live table per its frozen contract, and borrowers that must not
 * own the lifetime (src/declarator.c) can reach the live handle.
 */
SC_TypeTable *sc_type_table_handle(void);

#endif
