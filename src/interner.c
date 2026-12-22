#include "interner.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"
#include "scstd/string.h"

#include <stddef.h>
/*
 * Identifier interner (design sections 2.2 macro ownership, 3.3;
 * C standard section 61 series).
 *
 * REPRESENTATION:
 *   - Open addressed hash table keyed by the FULL spelling bytes
 *     (FNV-1a via sc_hash_string). Buckets are uint32_t arrays;
 *     bucket value 0 means empty, any other value v means "entry
 *     (v-1) is stored here". Bucket count stays a power of two so
 *     the index is hash & (count-1): no modulo, no overflow.
 *   - Entries are stable, append only records in the entry arena.
 *     Interned IDs are entry indices plus one, so ID 0 can mean
 *     "not interned" and IDs never change (the header contract).
 *   - Two bucket arenas alternate (active and staging) following the
 *     scstd/hash.c growth discipline: growth resets staging,
 *     allocates the doubled table there, reinserts from the stable
 *     entries, and only then swaps the arena roles and resets the
 *     old region (design section 4.8 rule 6).
 *   - Spellings are copied exactly once into the spelling arena,
 *     which is never rewound while the interner lives, so entry
 *     data pointers stay valid until sc_interner_destroy.
 *
 * ARENA LIFETIME (design section 4.8 storage reuse): the interner
 * owns four arena roles: active buckets, staging buckets, entries,
 * spellings. Historical bucket arrays and dead entry arrays from
 * doubling growth accumulate only inside their own arena until
 * destroy; they are bounded by the doubling series and reclaimed at
 * destroy. No other module may share these arenas.
 *
 * INSTANCE MODEL: one live interner at a time (the lexer pattern:
 * static state plus a live flag). A translation unit interns once
 * into one table. Creating while live destroys the previous state
 * first so repeated create/destroy cycles (tests, sequential
 * translation units) do not leak mappings.
 *
 * COMPLEXITY (ACS 24.1): intern is amortized expected O(1) per call
 * with a worst case O(n) rehash at growth; lookup is expected O(1)
 * and MUST NOT allocate (it only probes buckets). Memory is
 * O(spellings + entries + buckets).
 *
 * No stdio, no malloc, no VLA, no recursion. All loops are bounded
 * by bucket_count or entry_count; all size arithmetic is checked.
 */

#define SC_INTERNER_INITIAL_BUCKETS 64u   /* power of two, fixed */
#define SC_INTERNER_INITIAL_ENTRIES 64u   /* append array capacity */
#define SC_INTERNER_LOAD_NUM 4u           /* grow when occupancy*4 >= */
#define SC_INTERNER_LOAD_DEN 3u           /* bucket_count*3 (3/4 load) */

/*
 * Largest usable entry index: the bucket encoding stores index+1 in
 * a uint32_t and ID 0 is reserved, so entry_count MUST stay below
 * UINT32_MAX. Exceeding it reports SC_LIMIT_EXCEEDED (the documented
 * capacity overflow path) instead of wrapping an ID.
 */
#define SC_INTERNER_MAX_ENTRIES ((size_t)UINT32_MAX - 1u)

typedef struct {
    const char *data;   /* spelling bytes in the spelling arena; NULL
                           only for a zero length spelling */
    uint64_t hash;      /* FNV-1a of the spelling, cached for probes */
    uint32_t length;    /* spelling byte length */
    uint32_t reserved;  /* keeps 8 byte alignment; always 0 */
} SC_InternerEntry;

typedef struct SC_InternerState {
    uint32_t *active_buckets;   /* entry index+1 per slot; 0 = empty */
    size_t bucket_count;        /* power of two */
    size_t occupancy;           /* occupied slots; equals entry_count */
    SC_Arena active_bucket_arena;
    SC_Arena staging_bucket_arena;
    SC_InternerEntry *entries;  /* stable, append only */
    size_t entry_count;         /* live entries; IDs are index+1 */
    size_t entry_capacity;
    SC_Arena entry_arena;
    SC_Arena spelling_arena;
} SC_InternerState;

static SC_InternerState sc_interner_instance;
static bool sc_interner_live;

/* ---- helpers ---------------------------------------------------------- */

static uint32_t sc_interner_slot(uint64_t hash, size_t bucket_count)
{
    /* bucket_count is a power of two: the mask keeps the index in
     * range with no modulo and no overflow. */
    return (uint32_t)(hash & (uint64_t)(bucket_count - 1u));
}

static SC_String sc_interner_entry_spelling(const SC_InternerEntry *entry)
{
    SC_String spelling;
    spelling.data = entry->data;
    spelling.length = entry->length;
    return spelling;
}

/*
 * Probes the active table for an exact spelling match. Returns the
 * entry index, or SIZE_MAX when absent. Allocates nothing; the probe
 * is bounded by bucket_count.
 */
static size_t sc_interner_find(const SC_InternerState *in, SC_String spelling,
                               uint64_t hash)
{
    uint32_t slot = sc_interner_slot(hash, in->bucket_count);
    size_t step;

    for (step = 0u; step < in->bucket_count; ++step) {
        uint32_t encoded = in->active_buckets[slot];
        if (encoded == 0u) {
            return SIZE_MAX; /* empty slot ends the probe run */
        }
        {
            const SC_InternerEntry *entry = &in->entries[encoded - 1u];
            if (entry->hash == hash &&
                sc_str_equal(sc_interner_entry_spelling(entry), spelling)) {
                return (size_t)(encoded - 1u);
            }
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(in->bucket_count - 1u));
    }
    return SIZE_MAX;
}

/*
 * Doubles the bucket table using the staging swap discipline
 * (scstd/hash.c growth, design section 4.8). The active table stays
 * untouched on any failure. Worst case O(n) over all entries, which
 * amortizes to O(1) per intern.
 */
static SC_Status sc_interner_grow(SC_InternerState *in)
{
    size_t new_count;
    size_t new_bytes;
    uint32_t *new_buckets;
    SC_Arena swap_arena;
    size_t i;

    /* 1. The staging region is dead from the previous growth. */
    sc_arena_reset(&in->staging_bucket_arena);

    /* 2. Doubling MUST not overflow the size space. */
    if (in->bucket_count > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED; /* capacity overflow, documented */
    }
    new_count = in->bucket_count << 1u;
    if (!sc_checked_mul(new_count, sizeof(uint32_t), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }

    /* 3. Allocate the replacement table in staging. */
    new_buckets = (uint32_t *)sc_arena_alloc_zero(
        &in->staging_bucket_arena, new_bytes, _Alignof(uint32_t));
    if (new_buckets == NULL) {
        return SC_OUT_OF_MEMORY; /* active table fully intact */
    }

    /* Reinsert every entry from the stable entries array. */
    for (i = 0u; i < in->entry_count; ++i) {
        uint32_t slot = sc_interner_slot(in->entries[i].hash, new_count);
        size_t step = 0u;
        while (step < new_count) {
            if (new_buckets[slot] == 0u) {
                new_buckets[slot] = (uint32_t)(i + 1u);
                break;
            }
            slot = (uint32_t)((slot + 1u) & (uint32_t)(new_count - 1u));
            ++step;
        }
        /* Unreachable: occupancy is at most 3/4 of the OLD count and
         * the new count is double. The bound is kept so every loop
         * in this module is bounded without trusting the invariant. */
        if (step == new_count) {
            return SC_OUT_OF_MEMORY;
        }
    }

    /* 4. Success: swap the bucket arrays AND the arena roles, then
     * reset the old region (now the staging arena) for reuse. */
    swap_arena = in->active_bucket_arena;
    in->active_bucket_arena = in->staging_bucket_arena;
    in->staging_bucket_arena = swap_arena;

    in->active_buckets = new_buckets;
    in->bucket_count = new_count;
    in->occupancy = in->entry_count;

    sc_arena_reset(&in->staging_bucket_arena);
    return SC_OK;
}

/* ---- public interface -------------------------------------------------- */

SC_Interner *sc_interner_create(void)
{
    SC_InternerState *in = &sc_interner_instance;
    size_t bucket_bytes;
    size_t entry_bytes;
    uint32_t *buckets;
    SC_InternerEntry *entries;

    /* Repeated create without destroy: release the previous state so
     * mappings do not accumulate across sequential translation units. */
    if (sc_interner_live) {
        sc_interner_destroy(NULL);
    }

    if (sc_arena_init(&in->active_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&in->staging_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&in->entry_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&in->spelling_arena, 0u, 0u) != SC_OK) {
        return NULL;
    }

    if (!sc_checked_mul((size_t)SC_INTERNER_INITIAL_BUCKETS, sizeof(uint32_t),
                        &bucket_bytes) ||
        !sc_checked_mul((size_t)SC_INTERNER_INITIAL_ENTRIES,
                        sizeof(SC_InternerEntry), &entry_bytes)) {
        return NULL;
    }

    buckets = (uint32_t *)sc_arena_alloc_zero(
        &in->active_bucket_arena, bucket_bytes, _Alignof(uint32_t));
    entries = (SC_InternerEntry *)sc_arena_alloc_zero(
        &in->entry_arena, entry_bytes, _Alignof(SC_InternerEntry));
    if (buckets == NULL || entries == NULL) {
        return NULL;
    }

    in->active_buckets = buckets;
    in->bucket_count = SC_INTERNER_INITIAL_BUCKETS;
    in->occupancy = 0u;
    in->entries = entries;
    in->entry_count = 0u;
    in->entry_capacity = SC_INTERNER_INITIAL_ENTRIES;

    sc_interner_live = true;
    return (SC_Interner *)in;
}

void sc_interner_destroy(SC_Interner *interner)
{
    SC_InternerState *in = &sc_interner_instance;

    (void)interner; /* single instance: the handle is not the state */
    if (!sc_interner_live) {
        return;
    }
    sc_arena_destroy(&in->active_bucket_arena);
    sc_arena_destroy(&in->staging_bucket_arena);
    sc_arena_destroy(&in->entry_arena);
    sc_arena_destroy(&in->spelling_arena);
    in->active_buckets = NULL;
    in->entries = NULL;
    in->bucket_count = 0u;
    in->occupancy = 0u;
    in->entry_count = 0u;
    in->entry_capacity = 0u;
    sc_interner_live = false;
}

SC_Status sc_interner_intern(SC_Interner *interner, SC_String spelling,
                             uint32_t *id)
{
    SC_InternerState *in = &sc_interner_instance;
    uint64_t hash;
    size_t found;
    uint32_t slot;
    size_t step;
    char *copy;

    if (interner == NULL || id == NULL || !sc_interner_live ||
        (spelling.data == NULL && spelling.length != 0u)) {
        return SC_INVALID_ARGUMENT;
    }

    hash = sc_hash_string(spelling);
    found = sc_interner_find(in, spelling, hash);
    if (found != SIZE_MAX) {
        *id = (uint32_t)(found + 1u); /* stable: entries never move */
        return SC_OK;
    }

    /* Capacity overflow: the ID space is uint32_t with 0 reserved. */
    if (in->entry_count >= SC_INTERNER_MAX_ENTRIES) {
        return SC_LIMIT_EXCEEDED;
    }

    /* Grow the bucket table BEFORE inserting so the probe below runs
     * on the final table (3/4 load factor, same policy as scstd map). */
    if ((in->entry_count + 1u) * (size_t)SC_INTERNER_LOAD_NUM >=
        in->bucket_count * (size_t)SC_INTERNER_LOAD_DEN) {
        SC_Status growth = sc_interner_grow(in);
        if (growth != SC_OK) {
            return growth;
        }
    }

    /* Entry array growth: doubling with one copy; the dead array
     * stays in the entry arena until destroy (documented decision,
     * same as scstd/hash.c entry growth). */
    if (in->entry_count >= in->entry_capacity) {
        size_t new_capacity;
        size_t entry_bytes;
        SC_InternerEntry *new_entries;

        if (in->entry_capacity > (SIZE_MAX >> 1u)) {
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = in->entry_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_InternerEntry),
                            &entry_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_entries = (SC_InternerEntry *)sc_arena_alloc_zero(
            &in->entry_arena, entry_bytes, _Alignof(SC_InternerEntry));
        if (new_entries == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(new_entries, in->entries,
                  in->entry_count * sizeof(SC_InternerEntry));
        in->entries = new_entries;
        in->entry_capacity = new_capacity;
    }

    /* Copy the spelling ONCE into the spelling arena. */
    copy = NULL;
    if (spelling.length != 0u) {
        copy = (char *)sc_arena_alloc(&in->spelling_arena, spelling.length,
                                      1u);
        if (copy == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(copy, spelling.data, spelling.length);
    }

    /* Find the free slot on the (possibly grown) table. */
    slot = sc_interner_slot(hash, in->bucket_count);
    for (step = 0u; step < in->bucket_count; ++step) {
        if (in->active_buckets[slot] == 0u) {
            break;
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(in->bucket_count - 1u));
    }
    if (step == in->bucket_count) {
        /* Unreachable after the growth check; bounded and guarded. */
        return SC_OUT_OF_MEMORY;
    }

    {
        SC_InternerEntry *entry = &in->entries[in->entry_count];
        entry->data = copy;
        entry->hash = hash;
        entry->length = (uint32_t)spelling.length;
        entry->reserved = 0u;
        in->active_buckets[slot] = (uint32_t)(in->entry_count + 1u);
        in->entry_count++;
        in->occupancy++;
        *id = (uint32_t)in->entry_count; /* index+1, nonzero */
    }
    return SC_OK;
}

uint32_t sc_interner_lookup(const SC_Interner *interner, SC_String spelling)
{
    const SC_InternerState *in = &sc_interner_instance;

    (void)interner; /* single instance: the handle is not the state */
    if (!sc_interner_live || (spelling.data == NULL && spelling.length != 0u)) {
        return 0u;
    }
    {
        size_t found = sc_interner_find(in, spelling, sc_hash_string(spelling));
        return found == SIZE_MAX ? 0u : (uint32_t)(found + 1u);
    }
}

SC_String sc_interner_spelling(const SC_Interner *interner, uint32_t id)
{
    const SC_InternerState *in = &sc_interner_instance;

    (void)interner; /* single instance: the handle is not the state */
    if (!sc_interner_live || id == 0u || (size_t)id > in->entry_count) {
        /* Caller contract violation (header: "aborts the contract").
         * The defensive behavior is a fatal diagnostic plus an empty
         * view; there is no stdio abort path in this codebase. */
        SC_SourceLocation location;
        SC_String message;
        location.file_id = 0u;
        location.line = 0u;
        location.column = 0u;
        message.data = "interner spelling requested for an invalid id";
        message.length = 44u;
        sc_diag_emit(SC_DIAG_FATAL, location, message);
        {
            SC_String empty;
            empty.data = NULL;
            empty.length = 0u;
            return empty;
        }
    }
    return sc_interner_entry_spelling(&in->entries[id - 1u]);
}

size_t sc_interner_count(const SC_Interner *interner)
{
    const SC_InternerState *in = &sc_interner_instance;

    (void)interner; /* single instance: the handle is not the state */
    return sc_interner_live ? in->entry_count : 0u;
}
