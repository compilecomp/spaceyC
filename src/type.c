#include "type.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"

#include <stddef.h>
/*
 * Type descriptor table (design sections 1.3, 3.4, 4.8; C standard
 * sections 17, 20, 24).
 *
 * REPRESENTATION:
 *   - Open addressed hash table keyed by the FULL canonical descriptor:
 *     every SC_Type field plus the side payload (the array element count
 *     or the function parameter list). Buckets are uint32_t arrays;
 *     bucket value 0 means empty, any other value v means "record
 *     (v-1) is stored here". Bucket count stays a power of two so the
 *     index is hash & (count-1): no modulo, no overflow.
 *   - Records are stable, append only entries (the frozen descriptor
 *     plus a cached hash) in the record arena. Type ids are record
 *     indices plus one, so id 0 means "no type" and ids never change
 *     (the header contract). Records are immutable once committed, and
 *     a superseded record array stays owned by the record arena until
 *     destroy, so a pointer previously returned by sc_type_get keeps
 *     reading identical contents; ids, not pointers, are the stable
 *     identity.
 *   - Two bucket arenas alternate (active and staging) following the
 *     scstd/hash.c growth discipline: growth resets staging,
 *     allocates the doubled table there, reinserts from the stable
 *     records, and only then swaps the arena roles and resets the old
 *     region (design section 4.8 rule 6). Historical bucket arrays MUST
 *     NOT accumulate.
 *   - Side payloads live in one aux arena: array element counts in a
 *     growable uint32_t array; function lists as one allocation each
 *     ({param_count, param ids...} inline, per the module contract).
 *     aux_id selects the side slot and is assigned by the table at
 *     commit, so the descriptor aux_id is ignored for the ARRAY and
 *     FUNCTION kinds; for every other kind aux_id is a semantic field
 *     (the sign code for CHAR, the sign code plus the rank bit for
 *     INTEGER, 0 otherwise).
 *
 * CANONICALIZATION: the hash and the equality check cover every field
 * and the side payload, so two descriptors that mean the same C type
 * intern to one record and share one id. `f(void)` is normalized to a
 * zero parameter list at construction (C23 prototype semantics).
 * Parameter lists MUST already be adjusted (C23 6.7.6.3): array or
 * function parameter ids are rejected, never silently approximated.
 * The hash mixes field values only, so it is stable within a build.
 *
 * BUILTIN ROWS: sc_type_table_create interns the design section 1.3
 * LP64 (long and pointer 64 bit) data model rows below in
 * SC_BuiltinTypeId order, so the SC_TYPE_ID_* constants are stable
 * ids, not tags. The scalar table is centralized here; no other module
 * may duplicate target facts (design section 15).
 *
 * ARENA LIFETIME (design section 4.8 storage reuse): one arena per
 * lifetime role: active buckets, staging buckets, records, side
 * payloads. Doubling growth leaves the superseded array inside its own
 * arena until destroy; the series is bounded by the doubling schedule
 * and reclaimed at destroy. No other module may share these arenas.
 *
 * INSTANCE MODEL: one live table at a time (the singleton pattern
 * from src/interner.c). A second create while live is rejected with
 * NULL (the type.h contract, unlike the interner which recycles).
 * Destroy returns every arena to a clean state, so destroy then create
 * works (tests, sequential translation units).
 *
 * COMPLEXITY (C standard section 24.1): intern is amortized expected
 * O(1) per call with a worst case O(n) rehash at growth; lookup, get,
 * and the predicate accessors are expected O(1); sc_type_function_params
 * is O(p) in the parameter count. Auxiliary space is O(1) per call
 * besides the stored table.
 *
 * No stdio, no malloc, no VLA, no recursion. All loops are bounded by
 * bucket_count, record_count, or param_count; all size arithmetic is
 * checked.
 */

/* Load factor 3/4: grow when record_count*4 >= bucket_count*3. A
 * lookup performance parameter, not a memory limit (design 4.8). */
#define SC_TYPE_LOAD_NUM 4u
#define SC_TYPE_LOAD_DEN 3u

/*
 * Initial capacities. 32 buckets hold the 15 builtin rows plus 8
 * constructed records below the load threshold (the first growth runs
 * when the 24th record is interned); tests that force rehashes intern
 * past that. Side tables start empty and grow lazily.
 */
#define SC_TYPE_INITIAL_BUCKETS 32u
#define SC_TYPE_INITIAL_RECORDS 32u
#define SC_TYPE_INITIAL_AUX 16u

/*
 * Largest usable record index: the bucket encoding stores index+1 in
 * a uint32_t and id 0 is reserved, so record_count MUST stay below
 * UINT32_MAX. Exceeding it reports SC_LIMIT_EXCEEDED (the documented
 * capacity overflow path) instead of wrapping an id.
 */
#define SC_TYPE_MAX_RECORDS ((size_t)UINT32_MAX - 1u)

/*
 * Design section 1.3 LP64 data model: object pointer size and
 * alignment. Centralized here with the builtin rows below; no other
 * module may duplicate target facts.
 */
#define SC_TYPE_POINTER_SIZE 8u
#define SC_TYPE_POINTER_ALIGNMENT 8u

/* FNV-1a (Fowler Noll Vo) parameters for the canonicalization hash. */
#define SC_TYPE_FNV_OFFSET 14695981039346656037ull
#define SC_TYPE_FNV_PRIME 1099511628211ull

/*
 * INTEGER aux encoding (contract note, reported to the integrator):
 * the frozen header documents aux as "the sign code", but on the LP64
 * data model `long` and `long long` share size 8 and a sign code, so
 * the sign code alone cannot keep the promised stable ids 10 to 13
 * distinct (the header's own char rows exist because three distinct C
 * types of one size need three records). type.c therefore composes
 * INTEGER aux from the SC_TypeSign code in the low two bits plus one
 * rank bit: 0 marks the size's primary rank (short, int, long) and
 * bit 2 marks the long long rank. CHAR aux stays the plain sign code.
 */
#define SC_TYPE_AUX_SIGN_MASK 3u
#define SC_TYPE_AUX_RANK_LLONG ((uint32_t)1u << 2)

/*
 * Fatal diagnostic message for the sc_type_array_elements contract
 * abort (a non array id). The length is derived by sizeof, never hand
 * counted.
 */
static const char sc_type_non_array_message[] =
    "type table array elements requested for a non array id";

/*
 * Function side payload: the parameter count header with the parameter
 * ids stored inline in the SAME arena allocation (the module contract:
 * one allocation per function aux). The header is a 4 byte aligned
 * uint32_t, so the inline ids are aligned too.
 */
typedef struct {
    uint32_t param_count; /* parameters after f(void) normalization */
} SC_FunctionAux;

/*
 * Internal record: the frozen descriptor plus the cached
 * canonicalization hash, largest member first (C standard section
 * 18.2). The descriptor aux_id selects the side slot for ARRAY and
 * FUNCTION and carries the sign code for CHAR and the sign plus rank
 * encoding for INTEGER.
 */
typedef struct {
    uint64_t hash; /* full descriptor plus payload hash */
    SC_Type type;  /* frozen descriptor; ids are index+1 */
} SC_TypeRecord;

typedef struct SC_TypeState {
    uint32_t *active_buckets; /* record index+1 per slot; 0 = empty */
    size_t bucket_count;      /* power of two */
    SC_Arena active_bucket_arena;
    SC_Arena staging_bucket_arena;
    SC_TypeRecord *records;   /* stable, append only */
    size_t record_count;     /* live records; ids are index+1 */
    size_t record_capacity;
    SC_Arena record_arena;
    uint32_t *array_counts;   /* ARRAY side table, indexed by aux_id */
    size_t array_count_length;   /* committed slots */
    size_t array_count_capacity;
    SC_FunctionAux **function_lists; /* FUNCTION side table, by aux_id */
    size_t function_list_length;
    size_t function_list_capacity;
    SC_Arena aux_arena; /* side payloads and side index arrays */
} SC_TypeState;

static SC_TypeState sc_type_instance;
static bool sc_type_live;

/*
 * Design section 1.3 initial data model (LP64: long and pointer 64
 * bit, CHAR_BIT 8). This table is THE centralized target fact source
 * for scalar rows; create interns them in SC_BuiltinTypeId order so
 * the id constants in type.h are stable ids, not tags. Plain char,
 * signed char, and unsigned char are three distinct rows (three
 * distinct C types sharing size 1).
 */
static const SC_Type sc_type_builtin_rows[] = {
    /* 1 SC_TYPE_ID_VOID: size 0, alignment 1 */
    { .base_type = 0u, .size = 0u, .alignment = 1u, .aux_id = 0u,
      .kind = (uint16_t)SC_TYPE_VOID, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 2 SC_TYPE_ID_BOOL */
    { .base_type = 0u, .size = 1u, .alignment = 1u, .aux_id = 0u,
      .kind = (uint16_t)SC_TYPE_BOOL, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 3 SC_TYPE_ID_CHAR: plain char, sign code CHAR_PLAIN */
    { .base_type = 0u, .size = 1u, .alignment = 1u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_CHAR_PLAIN,
      .kind = (uint16_t)SC_TYPE_CHAR, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 4 SC_TYPE_ID_SCHAR: signed char */
    { .base_type = 0u, .size = 1u, .alignment = 1u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
      .kind = (uint16_t)SC_TYPE_CHAR, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 5 SC_TYPE_ID_UCHAR: unsigned char */
    { .base_type = 0u, .size = 1u, .alignment = 1u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED,
      .kind = (uint16_t)SC_TYPE_CHAR, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 6 SC_TYPE_ID_SHORT */
    { .base_type = 0u, .size = 2u, .alignment = 2u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 7 SC_TYPE_ID_USHORT */
    { .base_type = 0u, .size = 2u, .alignment = 2u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 8 SC_TYPE_ID_INT */
    { .base_type = 0u, .size = 4u, .alignment = 4u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 9 SC_TYPE_ID_UINT */
    { .base_type = 0u, .size = 4u, .alignment = 4u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 10 SC_TYPE_ID_LONG */
    { .base_type = 0u, .size = 8u, .alignment = 8u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 11 SC_TYPE_ID_ULONG */
    { .base_type = 0u, .size = 8u, .alignment = 8u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 12 SC_TYPE_ID_LLONG: rank bit marks the long long rank */
    { .base_type = 0u, .size = 8u, .alignment = 8u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_SIGNED | SC_TYPE_AUX_RANK_LLONG,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 13 SC_TYPE_ID_ULLONG: unsigned long long */
    { .base_type = 0u, .size = 8u, .alignment = 8u,
      .aux_id = (uint32_t)SC_TYPE_SIGN_UNSIGNED | SC_TYPE_AUX_RANK_LLONG,
      .kind = (uint16_t)SC_TYPE_INTEGER, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 14 SC_TYPE_ID_FLOAT */
    { .base_type = 0u, .size = 4u, .alignment = 4u, .aux_id = 0u,
      .kind = (uint16_t)SC_TYPE_FLOAT, .qualifiers = SC_TYPE_QUAL_NONE },
    /* 15 SC_TYPE_ID_DOUBLE */
    { .base_type = 0u, .size = 8u, .alignment = 8u, .aux_id = 0u,
      .kind = (uint16_t)SC_TYPE_FLOAT, .qualifiers = SC_TYPE_QUAL_NONE },
};

/*
 * Natural layout checks (design section 3.4; C standard section 18.2;
 * no packed attributes, design section 15). The frozen field set
 * (four uint32_t then two uint16_t) has natural size 20 and alignment
 * 4 on LP64: 16 + 4 bytes with no padding. The wave 3 brief expected
 * 24 bytes; that expectation does not match the natural layout of the
 * frozen fields, so the verified size is asserted here and the
 * mismatch is reported in the wave 3 report.
 */
_Static_assert(sizeof(SC_Type) == 20u,
               "SC_Type natural LP64 layout is 20 bytes");
_Static_assert(_Alignof(SC_Type) == 4u,
               "SC_Type natural alignment is 4");
/* Internal record: hash first (largest member first), padded to 32. */
_Static_assert(sizeof(SC_TypeRecord) == 32u,
               "internal record natural LP64 layout is 32 bytes");
/* The builtin row order MUST match the stable id constants in type.h. */
_Static_assert(
    sizeof(sc_type_builtin_rows) / sizeof(sc_type_builtin_rows[0]) ==
        (size_t)SC_TYPE_ID_BUILTIN_LAST,
    "builtin row count must equal SC_TYPE_ID_BUILTIN_LAST");

/* ---- helpers ---------------------------------------------------------- */

static uint32_t sc_type_slot(uint64_t hash, size_t bucket_count)
{
    /* bucket_count is a power of two: the mask keeps the index in
     * range with no modulo and no overflow. */
    return (uint32_t)(hash & (uint64_t)(bucket_count - 1u));
}

/* One FNV-1a round over a 32 bit word. */
static uint64_t sc_type_hash_word(uint64_t hash, uint32_t word)
{
    return (hash ^ (uint64_t)word) * SC_TYPE_FNV_PRIME;
}

/*
 * Parameter ids of a function payload: stored inline right after the
 * count header inside the same arena allocation.
 */
static uint32_t *sc_type_aux_params(SC_FunctionAux *aux)
{
    return (uint32_t *)(aux + 1);
}

/*
 * Descriptor for an id, or NULL when the id is 0 or out of range.
 * Worst case O(1); auxiliary space O(1).
 */
static const SC_Type *sc_type_record_at(const SC_TypeState *st, uint32_t id)
{
    if (id == 0u || (size_t)id > st->record_count) {
        return NULL;
    }
    return &st->records[id - 1u].type;
}

/*
 * Completeness per the implemented kinds (the type.h contract): void,
 * incomplete arrays, and the incomplete tag records are incomplete;
 * every other interned record is complete. A zero length array is
 * complete: only SC_TYPE_ARRAY_INCOMPLETE marks incompleteness.
 * Worst case O(1); auxiliary space O(1).
 */
static bool sc_type_record_complete(const SC_TypeState *st,
                                    const SC_Type *record)
{
    switch ((SC_TypeKind)record->kind) {
    case SC_TYPE_VOID:
    case SC_TYPE_STRUCT:
    case SC_TYPE_UNION:
    case SC_TYPE_ENUM:
        return false; /* tag completion arrives with M8 */
    case SC_TYPE_ARRAY:
        return st->array_counts[record->aux_id] !=
               SC_TYPE_ARRAY_INCOMPLETE;
    default:
        return true;
    }
}

/*
 * Canonicalization hash over the full descriptor plus the side
 * payload: every field word, then the element count for ARRAY or the
 * parameter list for FUNCTION; the semantic aux word covers the other
 * kinds. Worst case O(p) in the parameter count; auxiliary space O(1).
 */
static uint64_t sc_type_hash(const SC_Type *record,
                             const uint32_t *param_ids, size_t param_count,
                             uint32_t element_count)
{
    uint64_t hash = SC_TYPE_FNV_OFFSET;
    size_t i;

    hash = sc_type_hash_word(hash, record->base_type);
    hash = sc_type_hash_word(hash, record->size);
    hash = sc_type_hash_word(hash, record->alignment);
    hash = sc_type_hash_word(hash,
                             (uint32_t)record->kind |
                                 ((uint32_t)record->qualifiers << 16));
    if (record->kind == (uint16_t)SC_TYPE_ARRAY) {
        hash = sc_type_hash_word(hash, element_count);
    } else if (record->kind == (uint16_t)SC_TYPE_FUNCTION) {
        hash = sc_type_hash_word(hash, (uint32_t)param_count);
        for (i = 0u; i < param_count; ++i) {
            hash = sc_type_hash_word(hash, param_ids[i]);
        }
    } else {
        hash = sc_type_hash_word(hash, record->aux_id);
    }
    return hash;
}

/*
 * Full canonical equality: every field and the side payload. aux_id
 * is compared directly where it is semantic (the sign codes) and
 * through the payload for ARRAY and FUNCTION, where the table assigns
 * it. param_count is at most UINT32_MAX for a validated FUNCTION
 * candidate, so the byte count cannot overflow size_t. Worst case
 * O(p) in the parameter count; auxiliary space O(1).
 */
static bool sc_type_records_equal(const SC_TypeState *st,
                                  const SC_TypeRecord *existing,
                                  const SC_Type *record,
                                  const uint32_t *param_ids,
                                  size_t param_count, uint32_t element_count)
{
    if (existing->type.kind != record->kind ||
        existing->type.base_type != record->base_type ||
        existing->type.size != record->size ||
        existing->type.alignment != record->alignment ||
        existing->type.qualifiers != record->qualifiers) {
        return false;
    }
    if (record->kind == (uint16_t)SC_TYPE_ARRAY) {
        return st->array_counts[existing->type.aux_id] == element_count;
    }
    if (record->kind == (uint16_t)SC_TYPE_FUNCTION) {
        SC_FunctionAux *aux = st->function_lists[existing->type.aux_id];

        if (aux->param_count != (uint32_t)param_count) {
            return false;
        }
        return sc_memcmp(sc_type_aux_params(aux), param_ids,
                         param_count * sizeof(uint32_t)) == 0;
    }
    return existing->type.aux_id == record->aux_id;
}

/*
 * Probes the active table for a canonical match. Returns the record
 * index, or SIZE_MAX when absent. Allocates nothing; the probe is
 * bounded by bucket_count. Expected O(1), worst case O(n).
 */
static size_t sc_type_find(const SC_TypeState *st, const SC_Type *record,
                           const uint32_t *param_ids, size_t param_count,
                           uint32_t element_count, uint64_t hash)
{
    uint32_t slot = sc_type_slot(hash, st->bucket_count);
    size_t step;

    for (step = 0u; step < st->bucket_count; ++step) {
        uint32_t encoded = st->active_buckets[slot];
        if (encoded == 0u) {
            return SIZE_MAX; /* empty slot ends the probe run */
        }
        {
            const SC_TypeRecord *existing = &st->records[encoded - 1u];
            if (existing->hash == hash &&
                sc_type_records_equal(st, existing, record, param_ids,
                                      param_count, element_count)) {
                return (size_t)(encoded - 1u);
            }
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(st->bucket_count - 1u));
    }
    return SIZE_MAX;
}

/* ---- growth ------------------------------------------------------------ */

/*
 * Doubles the bucket table using the staging swap discipline
 * (scstd/hash.c growth, design section 4.8). The active table stays
 * untouched on any failure. Worst case O(n) over all records, which
 * amortizes to O(1) per intern.
 */
static SC_Status sc_type_grow_buckets(SC_TypeState *st)
{
    size_t new_count;
    size_t new_bytes;
    uint32_t *new_buckets;
    SC_Arena swap_arena;
    size_t i;

    /* 1. The staging region is dead from the previous growth. */
    sc_arena_reset(&st->staging_bucket_arena);

    /* 2. Doubling MUST not overflow the size space. */
    if (st->bucket_count > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_count = st->bucket_count << 1u;
    if (!sc_checked_mul(new_count, sizeof(uint32_t), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }

    /* 3. Allocate the replacement table in staging. */
    new_buckets = (uint32_t *)sc_arena_alloc_zero(
        &st->staging_bucket_arena, new_bytes, _Alignof(uint32_t));
    if (new_buckets == NULL) {
        return SC_OUT_OF_MEMORY; /* active table fully intact */
    }

    /* Reinsert every record from the stable records array. */
    for (i = 0u; i < st->record_count; ++i) {
        uint32_t slot = sc_type_slot(st->records[i].hash, new_count);
        size_t step = 0u;
        while (step < new_count) {
            if (new_buckets[slot] == 0u) {
                new_buckets[slot] = (uint32_t)(i + 1u);
                break;
            }
            slot = (uint32_t)((slot + 1u) & (uint32_t)(new_count - 1u));
            ++step;
        }
        /* Unreachable: record_count is at most 3/4 of the OLD count
         * and the new count is double. The bound is kept so every loop
         * in this module is bounded without trusting the invariant. */
        if (step == new_count) {
            return SC_OUT_OF_MEMORY;
        }
    }

    /* 4. Success: swap the bucket arrays AND the arena roles, then
     * reset the old region (now the staging arena) for reuse. */
    swap_arena = st->active_bucket_arena;
    st->active_bucket_arena = st->staging_bucket_arena;
    st->staging_bucket_arena = swap_arena;

    st->active_buckets = new_buckets;
    st->bucket_count = new_count;

    sc_arena_reset(&st->staging_bucket_arena);
    return SC_OK;
}

/*
 * Ensures one free slot at array_count_length in the ARRAY side table.
 * Why existing storage cannot serve: the frozen SC_Type is 20 bytes
 * with a uint32_t aux_id (design section 3.4), so element counts
 * cannot live inside the record; this side table owns them. Doubling
 * growth; the superseded array stays in the aux arena until destroy
 * (bounded by the doubling series, the documented interner/hash.c
 * decision). array_count_length is bounded by SC_TYPE_MAX_RECORDS, so
 * the copy byte count cannot overflow size_t. Worst case O(n) copy,
 * amortized O(1) per commit.
 */
static SC_Status sc_type_reserve_array_slot(SC_TypeState *st)
{
    if (st->array_count_length < st->array_count_capacity) {
        return SC_OK;
    }
    {
        size_t new_capacity;
        size_t new_bytes;
        uint32_t *new_counts;

        if (st->array_count_capacity > (SIZE_MAX >> 1u)) {
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = (st->array_count_capacity == 0u)
                           ? (size_t)SC_TYPE_INITIAL_AUX
                           : st->array_count_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(uint32_t), &new_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_counts = (uint32_t *)sc_arena_alloc_zero(
            &st->aux_arena, new_bytes, _Alignof(uint32_t));
        if (new_counts == NULL) {
            return SC_OUT_OF_MEMORY; /* live array preserved */
        }
        sc_memcpy(new_counts, st->array_counts,
                  st->array_count_length * sizeof(uint32_t));
        st->array_counts = new_counts;
        st->array_count_capacity = new_capacity;
        return SC_OK;
    }
}

/*
 * Ensures one free slot at function_list_length in the FUNCTION side
 * table. Why existing storage cannot serve: function payloads are
 * variable length allocations, so the side table stores one pointer
 * per function record; the pointer array cannot merge with the array
 * count table (different element kinds) or the record array (fixed
 * 32 byte entries). function_list_length is bounded by
 * SC_TYPE_MAX_RECORDS, so the copy byte count cannot overflow size_t.
 * Worst case O(n) copy, amortized O(1) per commit.
 */
static SC_Status sc_type_reserve_function_slot(SC_TypeState *st)
{
    if (st->function_list_length < st->function_list_capacity) {
        return SC_OK;
    }
    {
        size_t new_capacity;
        size_t new_bytes;
        SC_FunctionAux **new_lists;

        if (st->function_list_capacity > (SIZE_MAX >> 1u)) {
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = (st->function_list_capacity == 0u)
                           ? (size_t)SC_TYPE_INITIAL_AUX
                           : st->function_list_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_FunctionAux *),
                           &new_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_lists = (SC_FunctionAux **)sc_arena_alloc_zero(
            &st->aux_arena, new_bytes, _Alignof(SC_FunctionAux *));
        if (new_lists == NULL) {
            return SC_OUT_OF_MEMORY; /* live array preserved */
        }
        sc_memcpy(new_lists, st->function_lists,
                  st->function_list_length * sizeof(SC_FunctionAux *));
        st->function_lists = new_lists;
        st->function_list_capacity = new_capacity;
        return SC_OK;
    }
}

/* ---- validation -------------------------------------------------------- */

/*
 * Computes the ARRAY field roles for an element id and count: the size
 * is the checked product of count and element size while complete and
 * 0 while incomplete; the alignment is the element alignment. Rejects
 * a missing element id, a function element, an incomplete element,
 * and a product above UINT32_MAX (SC_OVERFLOW, never truncated).
 * Both factors are at most UINT32_MAX, so the product cannot overflow
 * a uint64_t. Worst case O(1); auxiliary space O(1).
 */
static SC_Status sc_type_array_geometry(const SC_TypeState *st,
                                        uint32_t element_id,
                                        uint32_t element_count,
                                        uint32_t *size_out,
                                        uint32_t *alignment_out)
{
    const SC_Type *element = sc_type_record_at(st, element_id);
    uint64_t product;

    if (element == NULL || element->kind == (uint16_t)SC_TYPE_FUNCTION ||
        !sc_type_record_complete(st, element)) {
        return SC_INVALID_ARGUMENT;
    }
    if (element_count != SC_TYPE_ARRAY_INCOMPLETE) {
        product = (uint64_t)element_count * (uint64_t)element->size;
        if (product > (uint64_t)UINT32_MAX) {
            return SC_OVERFLOW; /* documented, never truncated */
        }
        *size_out = (uint32_t)product;
    } else {
        *size_out = 0u;
    }
    *alignment_out = element->alignment;
    return SC_OK;
}

/*
 * Validates a descriptor against the SC_Type field roles (type.h) and
 * normalizes the function payload: a sole void parameter becomes a
 * zero parameter list (C23 `f(void)` prototype semantics), and the
 * list MUST already be adjusted (C23 6.7.6.3): array, function, or
 * void parameter ids outside the sole position are rejected, never
 * silently approximated. Aux handling: aux_id is ignored for ARRAY
 * and FUNCTION (the table assigns the side index) and is validated as
 * a semantic field for every other kind (the sign code for CHAR; the
 * sign code plus rank bit for INTEGER, see SC_TYPE_AUX_RANK_LLONG).
 * Returns SC_INVALID_ARGUMENT on violations and SC_OVERFLOW for an
 * unrepresentable array size.
 * Worst case O(p) in the parameter count; auxiliary space O(1).
 */
static SC_Status sc_type_validate(const SC_TypeState *st,
                                  const SC_Type *record,
                                  const uint32_t **param_ids,
                                  size_t *param_count,
                                  uint32_t element_count)
{
    uint16_t kind = record->kind;
    const SC_Type *base;

    if (kind > (uint16_t)SC_TYPE_ENUM) {
        return SC_INVALID_ARGUMENT; /* not an SC_TypeKind value */
    }
    if ((record->qualifiers & (uint16_t)~SC_TYPE_QUAL_KNOWN_MASK) != 0) {
        return SC_INVALID_ARGUMENT; /* unknown qualifier bits */
    }
    if ((record->qualifiers & SC_TYPE_QUAL_RESTRICT) != 0 &&
        kind != (uint16_t)SC_TYPE_POINTER) {
        return SC_INVALID_ARGUMENT; /* C23: restrict qualifies pointers */
    }

    switch ((SC_TypeKind)kind) {
    case SC_TYPE_VOID:
        if (record->base_type != 0u || record->size != 0u ||
            record->alignment != 1u || record->aux_id != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    case SC_TYPE_BOOL:
        if (record->base_type != 0u || record->size != 1u ||
            record->alignment != 1u || record->aux_id != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    case SC_TYPE_CHAR:
        if (record->base_type != 0u || record->size != 1u ||
            record->alignment != 1u ||
            record->aux_id > (uint32_t)SC_TYPE_SIGN_CHAR_PLAIN) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    case SC_TYPE_INTEGER: {
        uint32_t sign = record->aux_id & SC_TYPE_AUX_SIGN_MASK;
        uint32_t rank = record->aux_id >> 2;

        if (record->base_type != 0u ||
            (record->size != 2u && record->size != 4u &&
             record->size != 8u) ||
            record->alignment != record->size ||
            sign > (uint32_t)SC_TYPE_SIGN_UNSIGNED || rank > 1u ||
            (rank != 0u && record->size != 8u)) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    }
    case SC_TYPE_FLOAT:
        if (record->base_type != 0u ||
            (record->size != 4u && record->size != 8u) ||
            record->alignment != record->size || record->aux_id != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    case SC_TYPE_POINTER:
        base = sc_type_record_at(st, record->base_type);
        if (base == NULL || record->size != SC_TYPE_POINTER_SIZE ||
            record->alignment != SC_TYPE_POINTER_ALIGNMENT ||
            record->aux_id != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    case SC_TYPE_ARRAY: {
        uint32_t computed_size = 0u;
        uint32_t computed_alignment = 0u;
        SC_Status geometry = sc_type_array_geometry(
            st, record->base_type, element_count, &computed_size,
            &computed_alignment);

        if (geometry != SC_OK) {
            return geometry;
        }
        if (record->size != computed_size ||
            record->alignment != computed_alignment) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    }
    case SC_TYPE_FUNCTION:
        base = sc_type_record_at(st, record->base_type);
        if (base == NULL || record->size != 0u || record->alignment != 1u) {
            return SC_INVALID_ARGUMENT;
        }
        if (base->kind == (uint16_t)SC_TYPE_ARRAY ||
            base->kind == (uint16_t)SC_TYPE_FUNCTION) {
            return SC_INVALID_ARGUMENT; /* C23 return type constraint */
        }
        if (*param_ids == NULL && *param_count != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        if (*param_count > (size_t)UINT32_MAX) {
            /* The payload count field is a uint32_t. */
            return SC_LIMIT_EXCEEDED;
        }
        if (*param_count == 1u &&
            (*param_ids)[0] == (uint32_t)SC_TYPE_ID_VOID) {
            *param_count = 0u; /* f(void) normalization */
            *param_ids = NULL;
            break;
        }
        {
            size_t i;
            for (i = 0u; i < *param_count; ++i) {
                const SC_Type *param =
                    sc_type_record_at(st, (*param_ids)[i]);
                if (param == NULL ||
                    param->kind == (uint16_t)SC_TYPE_ARRAY ||
                    param->kind == (uint16_t)SC_TYPE_FUNCTION ||
                    param->kind == (uint16_t)SC_TYPE_VOID) {
                    return SC_INVALID_ARGUMENT;
                }
            }
        }
        break;
    case SC_TYPE_STRUCT:
    case SC_TYPE_UNION:
    case SC_TYPE_ENUM:
        if (record->base_type != 0u || record->size != 0u ||
            record->alignment != 0u || record->aux_id != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        break;
    default:
        return SC_INVALID_ARGUMENT; /* unreachable: kind range checked */
    }
    return SC_OK;
}

/* ---- commit ------------------------------------------------------------ */

/*
 * Commits a validated descriptor: finds the canonical record (all
 * fields plus side payload), or appends one record with its side
 * payload. Growth is checked and preserves the old live arrays on
 * failure. The side slot index is reserved first and committed with
 * the record: the side length is bumped only on success, so a failure
 * leaves the slot dead and reusable. The commit itself is field by
 * field (no 20 byte struct copy) and records are immutable afterwards.
 * record_count is bounded by SC_TYPE_MAX_RECORDS, so the copy byte
 * counts below cannot overflow size_t. Amortized expected O(1); worst
 * case O(n) when growth rehashes. Auxiliary space O(1) besides the
 * table.
 */
static SC_Status sc_type_intern_record(SC_TypeState *st, const SC_Type *record,
                                       const uint32_t *param_ids,
                                       size_t param_count,
                                       uint32_t element_count,
                                       uint32_t *out_id)
{
    uint64_t hash = sc_type_hash(record, param_ids, param_count,
                                 element_count);
    size_t found = sc_type_find(st, record, param_ids, param_count,
                                element_count, hash);
    uint32_t slot;
    size_t step;
    SC_FunctionAux *payload = NULL;

    if (found != SIZE_MAX) {
        *out_id = (uint32_t)(found + 1u); /* stable: ids never change */
        return SC_OK;
    }

    /* Capacity overflow: the id space is uint32_t with 0 reserved. */
    if (st->record_count >= SC_TYPE_MAX_RECORDS) {
        return SC_LIMIT_EXCEEDED;
    }

    /* Grow the bucket table BEFORE inserting so the probe below runs
     * on the final table (3/4 load factor, same policy as scstd map). */
    if ((st->record_count + 1u) * (size_t)SC_TYPE_LOAD_NUM >=
        st->bucket_count * (size_t)SC_TYPE_LOAD_DEN) {
        SC_Status growth = sc_type_grow_buckets(st);
        if (growth != SC_OK) {
            return growth;
        }
    }

    /* Record array growth: doubling with one copy; the superseded
     * array stays in the record arena until destroy (documented
     * decision, same as src/interner.c entry growth). */
    if (st->record_count >= st->record_capacity) {
        size_t new_capacity;
        size_t record_bytes;
        SC_TypeRecord *new_records;

        if (st->record_capacity > (SIZE_MAX >> 1u)) {
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = (st->record_capacity == 0u)
                           ? (size_t)SC_TYPE_INITIAL_RECORDS
                           : st->record_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_TypeRecord),
                           &record_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_records = (SC_TypeRecord *)sc_arena_alloc_zero(
            &st->record_arena, record_bytes, _Alignof(SC_TypeRecord));
        if (new_records == NULL) {
            return SC_OUT_OF_MEMORY; /* old array preserved */
        }
        sc_memcpy(new_records, st->records,
                  st->record_count * sizeof(SC_TypeRecord));
        st->records = new_records;
        st->record_capacity = new_capacity;
    }

    /* Side payload storage. */
    if (record->kind == (uint16_t)SC_TYPE_ARRAY) {
        SC_Status side = sc_type_reserve_array_slot(st);
        if (side != SC_OK) {
            return side;
        }
    } else if (record->kind == (uint16_t)SC_TYPE_FUNCTION) {
        /* One allocation {param_count, param ids...} in the aux
         * arena; the caller buffer is borrowed for the call only. */
        size_t param_bytes;
        size_t payload_bytes;
        SC_Status side = sc_type_reserve_function_slot(st);

        if (side != SC_OK) {
            return side;
        }
        if (!sc_checked_mul(param_count, sizeof(uint32_t), &param_bytes)) {
            return SC_OUT_OF_MEMORY; /* unreachable given the count bound */
        }
        if (!sc_checked_add(param_bytes, sizeof(SC_FunctionAux),
                            &payload_bytes)) {
            return SC_OUT_OF_MEMORY; /* unreachable given the count bound */
        }
        payload = (SC_FunctionAux *)sc_arena_alloc(
            &st->aux_arena, payload_bytes, _Alignof(SC_FunctionAux));
        if (payload == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        payload->param_count = (uint32_t)param_count;
        if (param_count != 0u) {
            sc_memcpy(sc_type_aux_params(payload), param_ids, param_bytes);
        }
    }

    /* Find the free slot on the (possibly grown) table. */
    slot = sc_type_slot(hash, st->bucket_count);
    for (step = 0u; step < st->bucket_count; ++step) {
        if (st->active_buckets[slot] == 0u) {
            break;
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(st->bucket_count - 1u));
    }
    if (step == st->bucket_count) {
        /* Unreachable after the growth check; bounded and guarded. */
        return SC_OUT_OF_MEMORY;
    }

    /* Commit. */
    {
        SC_TypeRecord *destination = &st->records[st->record_count];

        destination->hash = hash;
        destination->type.base_type = record->base_type;
        destination->type.size = record->size;
        destination->type.alignment = record->alignment;
        if (record->kind == (uint16_t)SC_TYPE_ARRAY) {
            destination->type.aux_id = (uint32_t)st->array_count_length;
            st->array_counts[st->array_count_length] = element_count;
            st->array_count_length++;
        } else if (record->kind == (uint16_t)SC_TYPE_FUNCTION) {
            destination->type.aux_id = (uint32_t)st->function_list_length;
            st->function_lists[st->function_list_length] = payload;
            st->function_list_length++;
        } else {
            destination->type.aux_id = record->aux_id;
        }
        destination->type.kind = record->kind;
        destination->type.qualifiers = record->qualifiers;
        st->active_buckets[slot] = (uint32_t)(st->record_count + 1u);
        st->record_count++;
        *out_id = (uint32_t)st->record_count; /* index+1, nonzero */
    }
    return SC_OK;
}

/*
 * Shared constructor tail: validates the descriptor then interns it.
 * Worst case O(n + p); auxiliary space O(1) besides the table.
 */
static SC_Status sc_type_intern_validated(SC_TypeState *st,
                                          const SC_Type *record,
                                          const uint32_t *param_ids,
                                          size_t param_count,
                                          uint32_t element_count,
                                          uint32_t *out_id)
{
    SC_Status status = sc_type_validate(st, record, &param_ids,
                                        &param_count, element_count);

    if (status != SC_OK) {
        return status;
    }
    return sc_type_intern_record(st, record, param_ids, param_count,
                                 element_count, out_id);
}

/*
 * Releases every arena and zeroes the state (the destroy path and the
 * create failure paths). Safe in any state: sc_arena_destroy on a
 * zeroed or never initialized arena is a no operation.
 */
static void sc_type_release(SC_TypeState *st)
{
    sc_arena_destroy(&st->active_bucket_arena);
    sc_arena_destroy(&st->staging_bucket_arena);
    sc_arena_destroy(&st->record_arena);
    sc_arena_destroy(&st->aux_arena);
    st->active_buckets = NULL;
    st->bucket_count = 0u;
    st->records = NULL;
    st->record_count = 0u;
    st->record_capacity = 0u;
    st->array_counts = NULL;
    st->array_count_length = 0u;
    st->array_count_capacity = 0u;
    st->function_lists = NULL;
    st->function_list_length = 0u;
    st->function_list_capacity = 0u;
    sc_type_live = false;
}

/* ---- public interface -------------------------------------------------- */

SC_TypeTable *sc_type_table_create(void)
{
    SC_TypeState *st = &sc_type_instance;
    size_t bucket_bytes;
    size_t record_bytes;
    uint32_t *buckets;
    SC_TypeRecord *records;
    size_t row_count = sizeof(sc_type_builtin_rows) /
                       sizeof(sc_type_builtin_rows[0]);
    size_t i;

    /* The type.h contract rejects a second create while the singleton
     * is live (caller error, tested); it does NOT recycle it. */
    if (sc_type_live) {
        return NULL;
    }

    if (sc_arena_init(&st->active_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->staging_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->record_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->aux_arena, 0u, 0u) != SC_OK) {
        sc_type_release(st); /* already initialized arenas are reclaimed */
        return NULL;
    }

    if (!sc_checked_mul((size_t)SC_TYPE_INITIAL_BUCKETS, sizeof(uint32_t),
                        &bucket_bytes) ||
        !sc_checked_mul((size_t)SC_TYPE_INITIAL_RECORDS,
                        sizeof(SC_TypeRecord), &record_bytes)) {
        sc_type_release(st);
        return NULL;
    }

    buckets = (uint32_t *)sc_arena_alloc_zero(
        &st->active_bucket_arena, bucket_bytes, _Alignof(uint32_t));
    records = (SC_TypeRecord *)sc_arena_alloc_zero(
        &st->record_arena, record_bytes, _Alignof(SC_TypeRecord));
    if (buckets == NULL || records == NULL) {
        sc_type_release(st);
        return NULL;
    }

    st->active_buckets = buckets;
    st->bucket_count = SC_TYPE_INITIAL_BUCKETS;
    st->records = records;
    st->record_count = 0u;
    st->record_capacity = SC_TYPE_INITIAL_RECORDS;
    st->array_counts = NULL;
    st->array_count_length = 0u;
    st->array_count_capacity = 0u;
    st->function_lists = NULL;
    st->function_list_length = 0u;
    st->function_list_capacity = 0u;

    /* Intern the design section 1.3 builtin rows through the full
     * validated path; a returned id MUST equal the row index plus one
     * so the SC_TYPE_ID_* constants are the stable ids the header
     * promises. O(b) in the builtin row count. */
    for (i = 0u; i < row_count; ++i) {
        uint32_t id = 0u;
        SC_Status status = sc_type_intern_validated(
            st, &sc_type_builtin_rows[i], NULL, 0u, 0u, &id);

        if (status != SC_OK || id != (uint32_t)(i + 1u)) {
            sc_type_release(st);
            return NULL;
        }
    }

    sc_type_live = true;
    return (SC_TypeTable *)st;
}

void sc_type_table_destroy(SC_TypeTable *table)
{
    if (table == NULL) {
        return; /* the header contract: a NULL table is a no operation */
    }
    if (!sc_type_live) {
        return; /* nothing to release; destroy is idempotent */
    }
    sc_type_release(&sc_type_instance);
}

SC_Status sc_type_pointer(SC_TypeTable *table, uint32_t base_id,
                          uint16_t qualifiers, uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;
    SC_Type descriptor;

    if (table == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    /* The shared validation rejects a missing base id, unknown
     * qualifier bits, and restrict on a non pointer record. */
    descriptor.base_type = base_id;
    descriptor.size = SC_TYPE_POINTER_SIZE;
    descriptor.alignment = SC_TYPE_POINTER_ALIGNMENT;
    descriptor.aux_id = 0u;
    descriptor.kind = (uint16_t)SC_TYPE_POINTER;
    descriptor.qualifiers = qualifiers;
    return sc_type_intern_validated(st, &descriptor, NULL, 0u, 0u, id);
}

SC_Status sc_type_array(SC_TypeTable *table, uint32_t element_id,
                        uint32_t element_count, uint16_t qualifiers,
                        uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;
    SC_Type descriptor;
    uint32_t size = 0u;
    uint32_t alignment = 0u;
    SC_Status geometry;

    if (table == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    /* Size and alignment per the SC_Type field roles; the shared
     * validation rechecks them through the same helper, so this is
     * the single rule source. */
    geometry = sc_type_array_geometry(st, element_id, element_count, &size,
                                     &alignment);
    if (geometry != SC_OK) {
        return geometry;
    }
    descriptor.base_type = element_id;
    descriptor.size = size;
    descriptor.alignment = alignment;
    descriptor.aux_id = 0u; /* the table assigns the side index */
    descriptor.kind = (uint16_t)SC_TYPE_ARRAY;
    descriptor.qualifiers = qualifiers;
    return sc_type_intern_validated(st, &descriptor, NULL, 0u, element_count,
                                    id);
}

SC_Status sc_type_function(SC_TypeTable *table, uint32_t return_id,
                           const uint32_t *param_ids, size_t param_count,
                           uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;
    SC_Type descriptor;

    if (table == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    /* The shared validation rejects a missing return id, an array or
     * function return, a NULL buffer with a nonzero count, and
     * unadjusted parameter ids, and normalizes a sole void parameter
     * to a zero parameter list. */
    descriptor.base_type = return_id;
    descriptor.size = 0u;
    descriptor.alignment = 1u;
    descriptor.aux_id = 0u; /* the table assigns the side index */
    descriptor.kind = (uint16_t)SC_TYPE_FUNCTION;
    descriptor.qualifiers = SC_TYPE_QUAL_NONE;
    return sc_type_intern_validated(st, &descriptor, param_ids, param_count,
                                    0u, id);
}

SC_Status sc_type_tag(SC_TypeTable *table, SC_TypeKind kind, uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;
    SC_Type descriptor;

    if (table == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    if (kind != SC_TYPE_STRUCT && kind != SC_TYPE_UNION &&
        kind != SC_TYPE_ENUM) {
        return SC_INVALID_ARGUMENT;
    }
    /* All tag records of one kind share one canonical record: tag
     * identity lives in the symbol table (namespace plus name), not
     * in the descriptor. Completion arrives with M8. */
    descriptor.base_type = 0u;
    descriptor.size = 0u;
    descriptor.alignment = 0u;
    descriptor.aux_id = 0u;
    descriptor.kind = (uint16_t)kind;
    descriptor.qualifiers = SC_TYPE_QUAL_NONE;
    return sc_type_intern_validated(st, &descriptor, NULL, 0u, 0u, id);
}

SC_Status sc_type_qualified(SC_TypeTable *table, uint32_t base_id,
                            uint16_t qualifiers_to_add, uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;
    const SC_Type *base;
    uint16_t combined;
    SC_Type descriptor;
    const uint32_t *param_ids = NULL;
    size_t param_count = 0u;
    uint32_t element_count = 0u;

    if (table == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    base = sc_type_record_at(st, base_id);
    if (base == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if ((qualifiers_to_add & (uint16_t)~SC_TYPE_QUAL_KNOWN_MASK) != 0) {
        return SC_INVALID_ARGUMENT; /* unknown bits */
    }
    combined = (uint16_t)(base->qualifiers | qualifiers_to_add);
    if ((combined & SC_TYPE_QUAL_RESTRICT) != 0 &&
        base->kind != (uint16_t)SC_TYPE_POINTER) {
        /* C23 constraint: restrict qualifies pointers only. */
        return SC_INVALID_ARGUMENT;
    }
    if (combined == base->qualifiers) {
        *id = base_id; /* idempotent: the added bits are already present */
        return SC_OK;
    }

    /* Carry the base side payload through: the qualified record keeps
     * the same element count or parameter list. */
    if (base->kind == (uint16_t)SC_TYPE_ARRAY) {
        element_count = st->array_counts[base->aux_id];
    } else if (base->kind == (uint16_t)SC_TYPE_FUNCTION) {
        SC_FunctionAux *aux = st->function_lists[base->aux_id];

        param_ids = sc_type_aux_params(aux);
        param_count = aux->param_count;
    }

    descriptor.base_type = base->base_type;
    descriptor.size = base->size;
    descriptor.alignment = base->alignment;
    descriptor.aux_id = base->aux_id; /* semantic for sign kinds */
    descriptor.kind = base->kind;
    descriptor.qualifiers = combined;
    return sc_type_intern_validated(st, &descriptor, param_ids, param_count,
                                    element_count, id);
}

SC_Status sc_type_intern(SC_TypeTable *table, const SC_Type *record,
                         const uint32_t *param_ids, size_t param_count,
                         uint32_t element_count, uint32_t *id)
{
    SC_TypeState *st = &sc_type_instance;

    if (table == NULL || record == NULL || id == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    return sc_type_intern_validated(st, record, param_ids, param_count,
                                    element_count, id);
}

const SC_Type *sc_type_get(const SC_TypeTable *table, uint32_t id)
{
    const SC_TypeState *st = &sc_type_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_type_live || id == 0u || (size_t)id > st->record_count) {
        return NULL; /* caller error: the header returns NULL */
    }
    return &st->records[id - 1u].type;
}

SC_Status sc_type_function_params(const SC_TypeTable *table, uint32_t id,
                                  uint32_t *out_ids, size_t capacity,
                                  size_t *out_count)
{
    const SC_TypeState *st = &sc_type_instance;
    const SC_Type *record;
    SC_FunctionAux *aux;

    if (table == NULL || out_count == NULL || !sc_type_live) {
        return SC_INVALID_ARGUMENT;
    }
    record = sc_type_record_at(st, id);
    if (record == NULL || record->kind != (uint16_t)SC_TYPE_FUNCTION) {
        return SC_INVALID_ARGUMENT; /* a non function id is a caller error */
    }
    if (out_ids == NULL && capacity != 0u) {
        return SC_INVALID_ARGUMENT;
    }
    aux = st->function_lists[record->aux_id];
    *out_count = (size_t)aux->param_count; /* set first: detection */
    if ((size_t)aux->param_count > capacity) {
        return SC_LIMIT_EXCEEDED; /* copies nothing */
    }
    if (aux->param_count != 0u) {
        /* param_count is at most UINT32_MAX by construction, so the
         * byte count cannot overflow size_t. */
        sc_memcpy(out_ids, sc_type_aux_params(aux),
                  (size_t)aux->param_count * sizeof(uint32_t));
    }
    return SC_OK;
}

uint32_t sc_type_array_elements(const SC_TypeTable *table, uint32_t id)
{
    const SC_TypeState *st = &sc_type_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_type_live || id == 0u || (size_t)id > st->record_count ||
        st->records[id - 1u].type.kind != (uint16_t)SC_TYPE_ARRAY) {
        /* Caller contract violation (header: "aborts the contract").
         * The defensive behavior is a fatal diagnostic plus a zero
         * count; there is no stdio abort path in this codebase. */
        SC_SourceLocation location;
        SC_String message;

        location.file_id = 0u;
        location.line = 0u;
        location.column = 0u;
        message.data = sc_type_non_array_message;
        message.length = sizeof(sc_type_non_array_message) - 1u;
        sc_diag_emit(SC_DIAG_FATAL, location, message);
        return 0u;
    }
    return st->array_counts[st->records[id - 1u].type.aux_id];
}

uint16_t sc_type_qualifiers(const SC_TypeTable *table, uint32_t id)
{
    const SC_TypeState *st = &sc_type_instance;
    const SC_Type *record;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_type_live) {
        return SC_TYPE_QUAL_NONE;
    }
    record = sc_type_record_at(st, id);
    return record == NULL ? SC_TYPE_QUAL_NONE : record->qualifiers;
}

bool sc_type_is_complete(const SC_TypeTable *table, uint32_t id)
{
    const SC_TypeState *st = &sc_type_instance;
    const SC_Type *record;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_type_live) {
        return false; /* conservative: an invalid id is incomplete */
    }
    record = sc_type_record_at(st, id);
    return record == NULL ? false : sc_type_record_complete(st, record);
}

size_t sc_type_table_count(const SC_TypeTable *table)
{
    const SC_TypeState *st = &sc_type_instance;

    (void)table; /* single instance: the handle is not the state */
    return sc_type_live ? st->record_count : 0u;
}

SC_TypeTable *sc_type_table_handle(void)
{
    /* The documented M4 accessor: the live handle or NULL. It does
     * not create (create keeps its frozen reject-while-live rule). */
    return sc_type_live ? (SC_TypeTable *)&sc_type_instance : NULL;
}

/* ---- compatibility (C23 6.2.7, the updated type.h contract) ------------- */

/*
 * Work stack entry for the iterative compatibility walk: one pair
 * of ids still to compare. Pointer chains and nested arrays of any
 * depth iterate through this stack; host recursion is forbidden per
 * ACS 24.1 and design section 3.6.
 */
typedef struct {
    uint32_t a;
    uint32_t b;
} SC_TypePair;

/* Initial pair stack capacity; doubling growth with a copy. */
#define SC_TYPE_COMPAT_INITIAL 8u

/*
 * Pushes one pair onto the work stack, growing it by checked
 * doubling when full. The stack lives between a mark and a rewind
 * of the aux arena (the caller owns that bracket), so the
 * superseded arrays are reclaimed with the rewind and nothing
 * survives the compatibility call. Worst case O(n) copy, amortized
 * O(1) per push.
 */
static bool sc_type_compat_push(SC_TypePair **stack, size_t *count,
                                 size_t *capacity, uint32_t a, uint32_t b,
                                 SC_Arena *arena)
{
    if (*count == *capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_TypePair *new_stack;

        if (*capacity > (SIZE_MAX >> 1u)) {
            return false;
        }
        new_capacity = (*capacity == 0u) ? (size_t)SC_TYPE_COMPAT_INITIAL
                                         : *capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_TypePair),
                            &new_bytes)) {
            return false;
        }
        new_stack = (SC_TypePair *)sc_arena_alloc(arena, new_bytes,
                                                  _Alignof(SC_TypePair));
        if (new_stack == NULL) {
            return false;
        }
        if (*count != 0u) {
            sc_memcpy(new_stack, *stack, *count * sizeof(SC_TypePair));
        }
        *stack = new_stack;
        *capacity = new_capacity;
    }
    (*stack)[*count].a = a;
    (*stack)[*count].b = b;
    (*count)++;
    return true;
}

/*
 * C23 6.2.7 type compatibility for the implemented kinds (the
 * updated type.h contract):
 *   - scalars (VOID, BOOL, CHAR, INTEGER, FLOAT): identical kind,
 *     qualifiers, size, and aux (the sign code, plus the rank bit
 *     for INTEGER), so plain char, signed char, and unsigned char
 *     stay distinct and long stays distinct from long long.
 *   - POINTER: the pointer qualifiers are compared as part of the
 *     record; the pointees must be compatible INCLUDING their
 *     qualifiers (`int *const` vs `int *` and `const int *` vs
 *     `int *` are both incompatible, C23 6.7.7 / 6.2.7).
 *   - ARRAY: element types compatible plus the count rule (both
 *     known and equal, or one unknown). Array record qualifiers are
 *     compared as well: C23 6.7.3 makes array qualifiers qualify the
 *     element, and the parser canonicalizes specifier qualifiers
 *     into the element, so a qualified array record and an
 *     unqualified one denote different element types.
 *   - FUNCTION: compatible returns plus pairwise compatible
 *     parameters; a lone void parameter list is the same prototype
 *     as a zero parameter list (the table already normalizes both at
 *     intern; the comparison normalizes defensively again).
 *   - STRUCT, UNION, ENUM: compatible only with the same record id
 *     (the header contract). All incomplete tag records of one kind
 *     share one canonical record by the table design, so tag
 *     identity itself lives in the symbol table; the consequence is
 *     documented in the M4 report: two distinct incomplete tags
 *     compare compatible here, and the parser layer owns tag names.
 *
 * Invalid ids (0, out of range) and a dead table are compatible
 * with nothing. The walk is iterative through an explicit pair
 * stack in a scratch bracket of the aux arena: worst case time
 * O(total derived type size), auxiliary space O(depth) pairs,
 * released by the rewind before returning. No recursion.
 */
bool sc_type_compatible(const SC_TypeTable *table, uint32_t a, uint32_t b)
{
    const SC_TypeState *st = &sc_type_instance;
    SC_TypeState *mutable_state = &sc_type_instance;
    SC_ArenaMark mark;
    SC_TypePair *stack = NULL;
    size_t stack_count = 0u;
    size_t stack_capacity = 0u;
    bool result = true;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_type_live) {
        return false;
    }
    if (a == 0u || b == 0u || (size_t)a > st->record_count ||
        (size_t)b > st->record_count) {
        return false; /* invalid ids: compatible with nothing */
    }
    if (a == b) {
        return true; /* one id: one canonical record */
    }

    mark = sc_arena_mark(&mutable_state->aux_arena);
    if (!sc_type_compat_push(&stack, &stack_count, &stack_capacity, a, b,
                             &mutable_state->aux_arena)) {
        (void)sc_arena_rewind(&mutable_state->aux_arena, mark);
        return false; /* resource failure: conservatively incompatible */
    }

    while (stack_count != 0u && result) {
        const SC_Type *ra;
        const SC_Type *rb;
        uint32_t id_a;
        uint32_t id_b;

        stack_count--;
        id_a = stack[stack_count].a;
        id_b = stack[stack_count].b;
        if (id_a == id_b) {
            continue; /* same record short circuits the comparison */
        }
        ra = &st->records[id_a - 1u].type;
        rb = &st->records[id_b - 1u].type;
        if (ra->kind != rb->kind || ra->qualifiers != rb->qualifiers) {
            result = false;
            break;
        }
        switch ((SC_TypeKind)ra->kind) {
        case SC_TYPE_VOID:
        case SC_TYPE_BOOL:
        case SC_TYPE_CHAR:
        case SC_TYPE_INTEGER:
        case SC_TYPE_FLOAT:
            /* Underlying scalar identity: size plus the semantic aux
             * word (sign code, rank bit). */
            result = ra->size == rb->size && ra->aux_id == rb->aux_id;
            break;
        case SC_TYPE_POINTER:
            /* Pointee compatibility includes pointee qualifiers: the
             * pointee pair is compared as a full record pair next.
             */
            if (!sc_type_compat_push(&stack, &stack_count,
                                     &stack_capacity, ra->base_type,
                                     rb->base_type,
                                     &mutable_state->aux_arena)) {
                result = false;
            }
            break;
        case SC_TYPE_ARRAY: {
            uint32_t count_a = st->array_counts[ra->aux_id];
            uint32_t count_b = st->array_counts[rb->aux_id];

            if (count_a != count_b &&
                count_a != SC_TYPE_ARRAY_INCOMPLETE &&
                count_b != SC_TYPE_ARRAY_INCOMPLETE) {
                result = false; /* both counts known and different */
                break;
            }
            if (!sc_type_compat_push(&stack, &stack_count,
                                     &stack_capacity, ra->base_type,
                                     rb->base_type,
                                     &mutable_state->aux_arena)) {
                result = false;
            }
            break;
        }
        case SC_TYPE_FUNCTION: {
            SC_FunctionAux *aux_a = st->function_lists[ra->aux_id];
            SC_FunctionAux *aux_b = st->function_lists[rb->aux_id];
            uint32_t *params_a = sc_type_aux_params(aux_a);
            uint32_t *params_b = sc_type_aux_params(aux_b);
            size_t count_a = aux_a->param_count;
            size_t count_b = aux_b->param_count;
            size_t i;

            /* Defensive lone void normalization: the intern path
             * already produces zero parameter lists for f(void), so
             * a raw [void] list cannot be interned; if one ever is,
             * the comparison still follows the contract. */
            if (count_a == 1u && params_a[0] == (uint32_t)SC_TYPE_ID_VOID) {
                count_a = 0u;
            }
            if (count_b == 1u && params_b[0] == (uint32_t)SC_TYPE_ID_VOID) {
                count_b = 0u;
            }
            if (count_a != count_b) {
                result = false;
                break;
            }
            /* Parameter pairs first, then the return pair; every
             * pair is independent, so order does not matter. */
            for (i = 0u; i < count_a && result; ++i) {
                if (!sc_type_compat_push(&stack, &stack_count,
                                         &stack_capacity, params_a[i],
                                         params_b[i],
                                         &mutable_state->aux_arena)) {
                    result = false;
                }
            }
            if (result &&
                !sc_type_compat_push(&stack, &stack_count,
                                     &stack_capacity, ra->base_type,
                                     rb->base_type,
                                     &mutable_state->aux_arena)) {
                result = false;
            }
            break;
        }
        case SC_TYPE_STRUCT:
        case SC_TYPE_UNION:
        case SC_TYPE_ENUM:
            /* The header contract: incomplete tag records are
             * compatible only with the same record id. */
            result = id_a == id_b;
            break;
        default:
            result = false; /* unreachable: kind range checked at intern */
            break;
        }
    }

    (void)sc_arena_rewind(&mutable_state->aux_arena, mark);
    return result;
}
