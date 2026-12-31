/*
 * Symbol and scope table (design sections 3.2, 3.5, 4.8; C standard
 * sections 17, 20, 21, 24, and the 34 to 49 storage reuse doctrine).
 *
 * REPRESENTATION:
 *   - Open addressed hash table keyed by the (namespace, name_id)
 *     pair. The probe hash packs the pair into one 64 bit word and
 *     runs the splitmix64 finalizer over it (sc_symbol_key_hash
 *     below). The finalizer is a bijection on 64 bit words, so two
 *     distinct keys never share a probe hash and hash equality is
 *     exact key equality. The constants are fixed, so the function
 *     is deterministic and stable within a build (design 4.6: no
 *     randomized seeds). Every record caches its hash, so probes and
 *     the growth rehash never touch spelling bytes.
 *   - Bucket cells are uint32_t: 0 is an empty cell, UINT32_MAX is a
 *     tombstone, any other value v means "record (v - 1) is bound
 *     here". bucket_count stays a power of two, so the cell index is
 *     hash & (count - 1): no modulo, no overflow. The record count
 *     cap keeps every encoded cell value below the tombstone.
 *   - Records are stable, append only SC_Symbol values in the symbol
 *     array. The live prefix is [0, symbol_count), and symbol_count is
 *     the insertion watermark of the current scope, so a scope pop
 *     rewinds the array and later scopes reuse the dead capacity
 *     (design 3.5: scope exit MUST NOT free a symbol individually).
 *     Superseded arrays stay in the symbol arena until destroy, so
 *     pointers previously returned by sc_symbol_get keep reading
 *     identical contents; the stable identity is the index.
 *   - Two bucket arenas alternate (active and staging) following the
 *     scstd/hash.c growth discipline (design section 4.8): growth
 *     resets staging, allocates the doubled cell array there,
 *     reinserts the live bindings, and swaps the arena roles only
 *     after the full rehash succeeds. The rehash walks the OLD CELLS
 *     rather than the whole symbol array, because a shadowed outer
 *     record sits below the watermark without being the live binding
 *     for its key: the cells are the authority on which bindings are
 *     live. Tombstones are dropped, so growth also sweeps dead cells.
 *     Historical bucket arrays MUST NOT accumulate.
 *
 * SCOPE STACK:
 *   - Scope records are {watermark, parent, undo_start, kind} in a
 *     growable arena array. The live scopes are a contiguous prefix:
 *     scope 0 is the file scope (parent SC_SCOPE_NONE) and every
 *     other scope has the previous scope as its parent. scope_count
 *     rewinds on pop, so scope ids are stack slots: a popped scope id
 *     is out of range immediately and a later push reuses the slot.
 *
 * UNDO LOG (design 3.5 scope exit):
 *   - Every INSERTED or SHADOWED binding appends exactly one entry
 *     {name_id, prev, ns}. prev is the index of the binding the
 *     insert hid, or SC_SYMBOL_INDEX_NONE when the key was unbound
 *     before. SAME_SCOPE_EXISTS appends nothing and changes nothing.
 *   - Entries are keyed by identity, never by cell position, because
 *     a growth rehash moves cells. Pop replays the entries of the
 *     scope in reverse order; each replay probes the key again and
 *     rewrites the cell it finds. A NONE prev writes a tombstone,
 *     never an empty cell: an empty restore would truncate another
 *     key's probe run (the open addressing deletion rule). An
 *     occupied prev is restored exactly as index + 1.
 *   - Pop then rewinds undo_count to the scope undo_start and
 *     symbol_count to the scope watermark. Dead entries and dead
 *     records stay in arena capacity and are reused by later scopes.
 *
 * ARENA ROLES (design 4.8 storage reuse): active buckets, staging
 * buckets, symbol records, scope records, and the undo log each own
 * one arena, because each role has its own growth history; no other
 * module may share these arenas. Array growth allocates the doubled
 * array in the same arena and leaves the superseded array there until
 * destroy: the series is bounded by the doubling schedule and
 * reclaimed at destroy (the documented scstd/hash.c decision).
 *
 * INSTANCE MODEL: one live table at a time (the singleton pattern
 * from src/interner.c). A second create while live is rejected with
 * NULL (the frozen symbol.h contract, unlike the interner which
 * recycles). Destroy returns every arena to a clean state, so
 * destroy then create works (tests, sequential translation units).
 *
 * COMPLEXITY (C standard section 24.1): insert and lookup are
 * expected O(1) with a worst case O(bucket_count) probe, and insert
 * amortizes its O(n) growth. Scope push is O(1) amortized; pop is
 * O(u) expected in the bindings the scope created and allocates
 * nothing. get, count, and the scope accessors are O(1). Auxiliary
 * space is O(1) per call besides the stored table.
 *
 * No stdio, no malloc, no VLA, no recursion. All loops are bounded by
 * bucket_count, symbol_count, undo_count, or scope_count; all size
 * arithmetic is checked.
 */

#include "symbol.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"

#include <stddef.h>

/*
 * Load factor 3/4, the scstd/hash.c and src/interner.c policy: growth
 * runs when the occupied cells would reach three quarters of the cell
 * count. Occupied counts live cells and tombstones, because both
 * extend probe runs. The comparison is written as
 * occupied + 1 >= count - count / 4 (exact for a power of two count),
 * so no unchecked size multiplication can wrap. A performance
 * parameter, not a memory limit (design 4.8).
 */

/*
 * Initial capacities. 16 cells hold 11 distinct keys below the load
 * threshold, so the first rehash runs when the 12th distinct key is
 * bound and a test forcing a rehash inserts more than 8 keys by
 * contract. Scope records start at 8 (blocks are shallow, growth is
 * checked doubling).
 */
#define SC_SYMBOL_INITIAL_BUCKETS 16u /* power of two, fixed */
#define SC_SYMBOL_INITIAL_SYMBOLS 16u /* record array capacity */
#define SC_SYMBOL_INITIAL_UNDOS 16u  /* undo log capacity */
#define SC_SYMBOL_INITIAL_SCOPES 8u  /* scope record capacity */

/*
 * Cell encodings. A cell is 0 when empty, UINT32_MAX when it holds a
 * tombstone (a deletion marker that a probe MUST step over), and the
 * symbol index plus one otherwise, so cell value 0 can never name a
 * record.
 */
#define SC_SYMBOL_CELL_EMPTY ((uint32_t)0u)
#define SC_SYMBOL_CELL_TOMBSTONE ((uint32_t)UINT32_MAX)

/*
 * Largest usable record count: cells encode index + 1 in a uint32_t
 * and UINT32_MAX is the tombstone, so symbol_count MUST stay at or
 * below UINT32_MAX - 1. Exceeding it reports SC_LIMIT_EXCEEDED (the
 * documented capacity overflow path) instead of wrapping an index.
 * The same uint32 bounds keep scope ids below SC_SCOPE_NONE and undo
 * entry starts inside uint32_t.
 */
#define SC_SYMBOL_MAX_SYMBOLS ((size_t)UINT32_MAX - 1u)
#define SC_SYMBOL_MAX_SCOPES ((size_t)UINT32_MAX)
#define SC_SYMBOL_MAX_UNDOS ((size_t)UINT32_MAX)

/*
 * Fatal diagnostic messages for the caller contract abort paths (the
 * scope accessors, whose header documents "aborts the contract"). The
 * lengths are derived by sizeof, never hand counted.
 */
static const char sc_symbol_invalid_parent_message[] =
    "symbol table scope parent requested for an out of range scope id";
static const char sc_symbol_invalid_kind_message[] =
    "symbol table scope kind requested for an out of range scope id";
static const char sc_symbol_invalid_index_message[] =
    "symbol table record requested for an out of range symbol index";

/*
 * Scope rollback entry (design 3.5). Exactly one entry exists for
 * every INSERTED or SHADOWED binding; pop replays the entries of the
 * scope in reverse order.
 */
typedef struct {
    uint32_t name_id; /* key half: the interned spelling id */
    uint32_t prev;    /* hidden binding index, or
                         SC_SYMBOL_INDEX_NONE when the key was unbound
                         before the insert */
    uint32_t ns;      /* key half: the namespace of the binding */
} SC_SymbolUndo;

/*
 * Scope record (design 3.5). undo_start is where this scope's undo log
 * entries begin; they run to the undo_count at pop time, so the half
 * open range [undo_start, undo_count) is exactly what the scope
 * inserted. watermark is the symbol count at push time; pop rewinds
 * symbol_count back to it.
 */
typedef struct {
    size_t watermark;    /* symbol array live count at push time */
    uint32_t parent;     /* parent scope id; SC_SCOPE_NONE for file */
    uint32_t undo_start; /* first undo entry owned by this scope */
    uint16_t kind;       /* SC_ScopeKind value */
    uint16_t reserved;   /* keeps the tail explicit; always 0 */
} SC_ScopeRecord;

typedef struct SC_SymbolState {
    SC_Symbol *symbols;       /* stable records; live prefix is a
                                * watermark, dead capacity reused */
    SC_ScopeRecord *scopes;   /* live scope stack; file scope at 0 */
    SC_SymbolUndo *undos;     /* rollback entries of live scopes */
    uint32_t *active_buckets; /* cell values: see the cell macros */
    size_t bucket_count;      /* power of two */
    size_t occupied;          /* non empty cells (live plus tombstone) */
    size_t symbol_count;      /* live records; the current watermark */
    size_t symbol_capacity;
    size_t scope_count;       /* live scopes; the current is the top */
    size_t scope_capacity;
    size_t undo_count;        /* entries owned by live scopes */
    size_t undo_capacity;
    SC_Arena active_bucket_arena;
    SC_Arena staging_bucket_arena;
    SC_Arena symbol_arena;
    SC_Arena scope_arena;
    SC_Arena undo_arena;
} SC_SymbolState;

static SC_SymbolState sc_symbol_instance;
static bool sc_symbol_live;

/*
 * Natural layout check on LP64 (long and pointer 64 bit). The frozen
 * record holds 8 hash bytes, four 4 byte fields, and two 2 byte
 * fields: 28 member bytes rounded to the 8 byte alignment of hash is
 * 32 bytes. The wave brief expected 24; the verified natural size is
 * 32, packed attributes are forbidden, so 32 is asserted here and the
 * difference is reported by the wave agent.
 */
_Static_assert(sizeof(SC_Symbol) == 32u,
               "natural LP64 size of SC_Symbol is 32 bytes");
_Static_assert(sizeof(SC_ScopeRecord) == 24u,
               "watermark first; 20 member bytes round to 24");
_Static_assert(sizeof(SC_SymbolUndo) == 12u,
               "three uint32_t fields, no padding");

/* ---- helpers ---------------------------------------------------------- */

/*
 * The current scope is the top of the live stack. scope_count is at
 * least 1 while the table is live (the file scope never pops), so the
 * subtraction cannot wrap. O(1).
 */
static uint32_t sc_symbol_current_id(const SC_SymbolState *st)
{
    return (uint32_t)(st->scope_count - 1u);
}

/*
 * Cell index of a hash. bucket_count is a power of two, so the mask
 * keeps the index in range with no modulo and no overflow.
 */
static uint32_t sc_symbol_slot(uint64_t hash, size_t bucket_count)
{
    return (uint32_t)(hash & (uint64_t)(bucket_count - 1u));
}

/*
 * Probe hash of the (namespace, name_id) key. The pair is packed into
 * one 64 bit word (ns in the high half, name_id in the low half) and
 * mixed by the splitmix64 finalizer: xor shift 30, multiply, xor shift
 * 27, multiply, xor shift 31. Every step is a bijection on 64 bit
 * words (an xor shift is invertible and both multipliers are odd), so
 * distinct keys always produce distinct hashes and hash equality is
 * exact key equality. The constants are fixed, so the function is
 * deterministic and stable within a build (design 4.6). Worst case
 * time O(1); auxiliary space O(1).
 */
static uint64_t sc_symbol_key_hash(uint32_t ns, uint32_t name_id)
{
    uint64_t z = ((uint64_t)ns << 32) | (uint64_t)name_id;

    z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31u);
}

/*
 * Finds the live cell of a key. Returns the bound record index, or
 * SIZE_MAX when the key is unbound; *slot_out (when not NULL) receives
 * the cell that holds the binding. The probe steps over tombstones and
 * stops at the first empty cell; a live binding is always reachable
 * before an empty cell in its own run, because an insert places the
 * key in the first free cell of its run and a pop writes tombstones
 * rather than empty cells. Allocates nothing; bounded by bucket_count.
 * Expected O(1), worst case O(bucket_count).
 */
static size_t sc_symbol_find_cell(const SC_SymbolState *st, uint64_t hash,
                                  uint32_t name_id, uint32_t *slot_out)
{
    uint32_t slot = sc_symbol_slot(hash, st->bucket_count);
    size_t step;

    for (step = 0u; step < st->bucket_count; ++step) {
        uint32_t encoded = st->active_buckets[slot];
        if (encoded == SC_SYMBOL_CELL_EMPTY) {
            return SIZE_MAX; /* empty cell ends the probe run */
        }
        if (encoded != SC_SYMBOL_CELL_TOMBSTONE) {
            const SC_Symbol *record = &st->symbols[encoded - 1u];
            if (record->hash == hash && record->name_id == name_id) {
                if (slot_out != NULL) {
                    *slot_out = slot;
                }
                return (size_t)(encoded - 1u);
            }
        }
        slot = (uint32_t)((slot + 1u) &
                          (uint32_t)(st->bucket_count - 1u));
    }
    return SIZE_MAX;
}

/*
 * Emits the fatal diagnostic for a caller contract abort. The location
 * is zeroed: the caller of an out of range accessor has no trustworthy
 * source position to report. O(1); allocates nothing.
 */
static void sc_symbol_abort(const char *data, size_t length)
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

/* ---- growth ----------------------------------------------------------- */

/*
 * Doubles the cell array using the staging swap discipline
 * (scstd/hash.c growth, design section 4.8). The active table stays
 * untouched on any failure. Worst case O(bucket_count), which
 * amortizes to O(1) per insert; auxiliary space is the new cell array
 * inside the staging arena.
 */
static SC_Status sc_symbol_grow_buckets(SC_SymbolState *st)
{
    size_t new_count;
    size_t new_bytes;
    uint32_t *new_buckets;
    SC_Arena swap_arena;
    size_t occupied_after = 0u;
    size_t i;

    /* 1. The staging region is dead from the previous growth. */
    sc_arena_reset(&st->staging_bucket_arena);

    /* 2. Doubling MUST not overflow the size space, and the cell
     * index space of a uint32_t table ends at 2^32 cells. */
    if (st->bucket_count > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_count = st->bucket_count << 1u;
    if (new_count > (size_t)UINT32_MAX + 1u) {
        return SC_LIMIT_EXCEEDED;
    }
    if (!sc_checked_mul(new_count, sizeof(uint32_t), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }

    /* 3. Allocate the replacement table in staging. */
    new_buckets = (uint32_t *)sc_arena_alloc_zero(
        &st->staging_bucket_arena, new_bytes, _Alignof(uint32_t));
    if (new_buckets == NULL) {
        return SC_OUT_OF_MEMORY; /* active table fully intact */
    }

    /* Reinsert every live binding by walking the old cells. A shadowed
     * outer record is below the symbol watermark but is not the live
     * binding for its key, so the cells, not the record array, decide
     * what is live. Cell values are record indices and records never
     * move, so the new cells hold the same values. Tombstones are
     * simply not carried over, which sweeps dead cells. */
    for (i = 0u; i < st->bucket_count; ++i) {
        uint32_t encoded = st->active_buckets[i];
        uint32_t slot;
        size_t step = 0u;

        if (encoded == SC_SYMBOL_CELL_EMPTY ||
            encoded == SC_SYMBOL_CELL_TOMBSTONE) {
            continue;
        }
        slot = sc_symbol_slot(st->symbols[encoded - 1u].hash, new_count);
        while (step < new_count) {
            if (new_buckets[slot] == SC_SYMBOL_CELL_EMPTY) {
                new_buckets[slot] = encoded;
                occupied_after++;
                break;
            }
            slot = (uint32_t)((slot + 1u) &
                               (uint32_t)(new_count - 1u));
            ++step;
        }
        if (step == new_count) {
            /* Unreachable: live bindings stay below 3/4 of the old
             * count, so the doubled table always has room. The bound
             * is kept so no loop runs without one. */
            return SC_OUT_OF_MEMORY;
        }
    }

    /* 4. Success: swap the cell arrays AND the arena roles, then reset
     * the old region (now referenced through staging) for reuse. */
    swap_arena = st->active_bucket_arena;
    st->active_bucket_arena = st->staging_bucket_arena;
    st->staging_bucket_arena = swap_arena;

    st->active_buckets = new_buckets;
    st->bucket_count = new_count;
    st->occupied = occupied_after; /* live cells only; tombstones swept */

    sc_arena_reset(&st->staging_bucket_arena);
    return SC_OK;
}

/*
 * Doubles the symbol record array. The superseded array stays in the
 * symbol arena until destroy (bounded doubling series, the documented
 * scstd/hash.c decision); the live prefix is copied in one sc_memcpy
 * and records never move afterward, so indices, cells, and undo
 * entries stay valid. The new region beyond the copied prefix is zero
 * initialized. Worst case O(n) in the record count, amortized O(1)
 * per insert; auxiliary space is the new array.
 */
static SC_Status sc_symbol_grow_symbols(SC_SymbolState *st)
{
    size_t new_capacity;
    size_t new_bytes;
    size_t copy_bytes;
    SC_Symbol *new_symbols;

    if (st->symbol_capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = st->symbol_capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_Symbol), &new_bytes) ||
        !sc_checked_mul(st->symbol_count, sizeof(SC_Symbol), &copy_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_symbols = (SC_Symbol *)sc_arena_alloc_zero(
        &st->symbol_arena, new_bytes, _Alignof(SC_Symbol));
    if (new_symbols == NULL) {
        return SC_OUT_OF_MEMORY; /* old array and counts intact */
    }
    sc_memcpy(new_symbols, st->symbols, copy_bytes);
    st->symbols = new_symbols;
    st->symbol_capacity = new_capacity;
    return SC_OK;
}

/*
 * Doubles the undo log array. The superseded array stays in the undo
 * arena until destroy; the live prefix is copied in one sc_memcpy.
 * Dead entries beyond the watermark of the current scope are not
 * copied: pop rewinds the count below them before they can be read.
 * Worst case O(u) in the entry count, amortized O(1) per insert.
 */
static SC_Status sc_symbol_grow_undos(SC_SymbolState *st)
{
    size_t new_capacity;
    size_t new_bytes;
    size_t copy_bytes;
    SC_SymbolUndo *new_undos;

    if (st->undo_capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = st->undo_capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_SymbolUndo), &new_bytes) ||
        !sc_checked_mul(st->undo_count, sizeof(SC_SymbolUndo),
                       &copy_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_undos = (SC_SymbolUndo *)sc_arena_alloc_zero(
        &st->undo_arena, new_bytes, _Alignof(SC_SymbolUndo));
    if (new_undos == NULL) {
        return SC_OUT_OF_MEMORY; /* old array and counts intact */
    }
    sc_memcpy(new_undos, st->undos, copy_bytes);
    st->undos = new_undos;
    st->undo_capacity = new_capacity;
    return SC_OK;
}

/*
 * Doubles the scope record array. The live scopes are a contiguous
 * prefix; the superseded array stays in the scope arena until
 * destroy. Worst case O(s) in the scope count, amortized O(1) per
 * push.
 */
static SC_Status sc_symbol_grow_scopes(SC_SymbolState *st)
{
    size_t new_capacity;
    size_t new_bytes;
    size_t copy_bytes;
    SC_ScopeRecord *new_scopes;

    if (st->scope_capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = st->scope_capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_ScopeRecord), &new_bytes) ||
        !sc_checked_mul(st->scope_count, sizeof(SC_ScopeRecord),
                       &copy_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_scopes = (SC_ScopeRecord *)sc_arena_alloc_zero(
        &st->scope_arena, new_bytes, _Alignof(SC_ScopeRecord));
    if (new_scopes == NULL) {
        return SC_OUT_OF_MEMORY; /* old array and counts intact */
    }
    sc_memcpy(new_scopes, st->scopes, copy_bytes);
    st->scopes = new_scopes;
    st->scope_capacity = new_capacity;
    return SC_OK;
}

/* ---- rollback --------------------------------------------------------- */

/*
 * Replays one undo entry: probes the key again (identity keyed, never
 * by cell position, because growth rehashes move cells) and restores
 * the exact prior cell content. A previously unbound key becomes a
 * tombstone, never an empty cell: an empty restore would truncate
 * another key's probe run. A hidden binding is restored as index + 1.
 * Expected O(1), worst case O(bucket_count); allocates nothing.
 */
static SC_Status sc_symbol_restore_binding(SC_SymbolState *st,
                                           const SC_SymbolUndo *entry)
{
    uint64_t hash = sc_symbol_key_hash(entry->ns, entry->name_id);
    uint32_t slot = sc_symbol_slot(hash, st->bucket_count);
    size_t step;

    for (step = 0u; step < st->bucket_count; ++step) {
        uint32_t encoded = st->active_buckets[slot];

        if (encoded == SC_SYMBOL_CELL_EMPTY) {
            break; /* the run ends before the binding: invariant break */
        }
        if (encoded != SC_SYMBOL_CELL_TOMBSTONE) {
            const SC_Symbol *record = &st->symbols[encoded - 1u];

            if (record->hash == hash && record->name_id == entry->name_id) {
                st->active_buckets[slot] =
                    entry->prev == SC_SYMBOL_INDEX_NONE
                        ? SC_SYMBOL_CELL_TOMBSTONE
                        : entry->prev + 1u;
                return SC_OK;
            }
        }
        slot = (uint32_t)((slot + 1u) &
                          (uint32_t)(st->bucket_count - 1u));
    }
    /* Unreachable: the popped scope's binding is the visible cell for
     * the key and pop replays entries in reverse order. Guarded so a
     * corrupted table cannot loop without a bound. */
    return SC_ERROR;
}

/*
 * Destroys every arena and clears the state fields. Safe on a clean,
 * partially initialized, or fully live state, so every create failure
 * path and destroy share it. O(1).
 */
static void sc_symbol_release_state(SC_SymbolState *st)
{
    sc_arena_destroy(&st->active_bucket_arena);
    sc_arena_destroy(&st->staging_bucket_arena);
    sc_arena_destroy(&st->symbol_arena);
    sc_arena_destroy(&st->scope_arena);
    sc_arena_destroy(&st->undo_arena);
    st->active_buckets = NULL;
    st->symbols = NULL;
    st->scopes = NULL;
    st->undos = NULL;
    st->bucket_count = 0u;
    st->occupied = 0u;
    st->symbol_count = 0u;
    st->symbol_capacity = 0u;
    st->scope_count = 0u;
    st->scope_capacity = 0u;
    st->undo_count = 0u;
    st->undo_capacity = 0u;
}

/* ---- public interface -------------------------------------------------- */

/*
 * Creates the singleton with the file scope already pushed as scope 0.
 * Fixed initial allocations; worst case time O(1), auxiliary space the
 * four initial arrays. Every failure path releases the arenas and
 * leaves no live state.
 */
SC_SymbolTable *sc_symbol_table_create(void)
{
    SC_SymbolState *st = &sc_symbol_instance;
    size_t bucket_bytes;
    size_t symbol_bytes;
    size_t scope_bytes;
    size_t undo_bytes;
    uint32_t *buckets;
    SC_Symbol *symbols;
    SC_ScopeRecord *scopes;
    SC_SymbolUndo *undos;
    SC_ScopeRecord *file;

    /* The frozen contract rejects a second live table outright. */
    if (sc_symbol_live) {
        return NULL;
    }

    if (sc_arena_init(&st->active_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->staging_bucket_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->symbol_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->scope_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&st->undo_arena, 0u, 0u) != SC_OK) {
        sc_symbol_release_state(st); /* clean on every failure path */
        return NULL;
    }

    if (!sc_checked_mul((size_t)SC_SYMBOL_INITIAL_BUCKETS,
                        sizeof(uint32_t), &bucket_bytes) ||
        !sc_checked_mul((size_t)SC_SYMBOL_INITIAL_SYMBOLS,
                        sizeof(SC_Symbol), &symbol_bytes) ||
        !sc_checked_mul((size_t)SC_SYMBOL_INITIAL_SCOPES,
                        sizeof(SC_ScopeRecord), &scope_bytes) ||
        !sc_checked_mul((size_t)SC_SYMBOL_INITIAL_UNDOS,
                        sizeof(SC_SymbolUndo), &undo_bytes)) {
        sc_symbol_release_state(st);
        return NULL;
    }

    buckets = (uint32_t *)sc_arena_alloc_zero(
        &st->active_bucket_arena, bucket_bytes, _Alignof(uint32_t));
    symbols = (SC_Symbol *)sc_arena_alloc_zero(
        &st->symbol_arena, symbol_bytes, _Alignof(SC_Symbol));
    scopes = (SC_ScopeRecord *)sc_arena_alloc_zero(
        &st->scope_arena, scope_bytes, _Alignof(SC_ScopeRecord));
    undos = (SC_SymbolUndo *)sc_arena_alloc_zero(
        &st->undo_arena, undo_bytes, _Alignof(SC_SymbolUndo));
    if (buckets == NULL || symbols == NULL || scopes == NULL ||
        undos == NULL) {
        sc_symbol_release_state(st);
        return NULL;
    }

    st->active_buckets = buckets;
    st->bucket_count = SC_SYMBOL_INITIAL_BUCKETS;
    st->occupied = 0u;
    st->symbols = symbols;
    st->symbol_count = 0u;
    st->symbol_capacity = SC_SYMBOL_INITIAL_SYMBOLS;
    st->scopes = scopes;
    st->scope_count = 1u; /* the file scope exists as scope 0 */
    st->scope_capacity = SC_SYMBOL_INITIAL_SCOPES;
    st->undos = undos;
    st->undo_count = 0u;
    st->undo_capacity = SC_SYMBOL_INITIAL_UNDOS;

    file = &st->scopes[0];
    file->watermark = 0u;
    file->parent = SC_SCOPE_NONE;
    file->undo_start = 0u;
    file->kind = (uint16_t)SC_SCOPE_FILE;
    file->reserved = 0u;

    sc_symbol_live = true;
    return (SC_SymbolTable *)st;
}

/* Releases every arena; O(1). A dead or NULL table is a no operation. */
void sc_symbol_table_destroy(SC_SymbolTable *table)
{
    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live) {
        return;
    }
    sc_symbol_release_state(&sc_symbol_instance);
    sc_symbol_live = false;
}

/*
 * Pushes a scope on top of the current one. Expected O(1); worst case
 * O(scope_count) when the scope array doubles (amortized O(1)). The
 * record fields are the rollback contract of pop: parent, undo_start,
 * and watermark.
 */
SC_Status sc_symbol_scope_push(SC_SymbolTable *table,
                               SC_ScopeKind kind, uint32_t *scope_id)
{
    SC_SymbolState *st = &sc_symbol_instance;
    SC_ScopeRecord *scope;

    if (table == NULL || scope_id == NULL || !sc_symbol_live) {
        return SC_INVALID_ARGUMENT;
    }
    if ((uint32_t)kind > (uint32_t)SC_SCOPE_PROTOTYPE) {
        return SC_INVALID_ARGUMENT; /* outside the frozen enumeration */
    }
    if (kind == SC_SCOPE_FILE) {
        /* The file scope exists exactly once, as scope 0. */
        return SC_INVALID_ARGUMENT;
    }
    if (st->scope_count >= SC_SYMBOL_MAX_SCOPES) {
        return SC_LIMIT_EXCEEDED; /* the scope id space is exhausted */
    }
    if (st->scope_count == st->scope_capacity) {
        SC_Status growth = sc_symbol_grow_scopes(st);

        if (growth != SC_OK) {
            return growth;
        }
    }

    scope = &st->scopes[st->scope_count];
    scope->watermark = st->symbol_count;
    scope->parent = sc_symbol_current_id(st);
    scope->undo_start = (uint32_t)st->undo_count;
    scope->kind = (uint16_t)kind;
    scope->reserved = 0u;

    *scope_id = (uint32_t)st->scope_count; /* the new stack top */
    st->scope_count++;
    return SC_OK;
}

/*
 * Pops the current scope. Replay is O(u) expected in the bindings the
 * scope created, one bounded probe each. Pop allocates nothing: it
 * only rewrites existing cells and rewinds three counts. Only the
 * stack top is poppable, so pop order is enforced by construction.
 */
SC_Status sc_symbol_scope_pop(SC_SymbolTable *table)
{
    SC_SymbolState *st = &sc_symbol_instance;
    SC_ScopeRecord *scope;
    size_t i;

    if (table == NULL || !sc_symbol_live) {
        return SC_INVALID_ARGUMENT;
    }
    if (st->scope_count <= 1u) {
        /* Only the file scope is live: it is never popped. */
        return SC_INVALID_ARGUMENT;
    }
    scope = &st->scopes[st->scope_count - 1u];

    /* Reverse insertion order: last in first out (LIFO). */
    for (i = st->undo_count; i > (size_t)scope->undo_start; --i) {
        SC_Status restored = sc_symbol_restore_binding(st, &st->undos[i - 1u]);

        if (restored != SC_OK) {
            /* Unreachable guard; the table stays consistent up to the
             * previously replayed entry. */
            return restored;
        }
    }
    st->undo_count = (size_t)scope->undo_start;
    st->symbol_count = scope->watermark;
    st->scope_count--; /* the parent becomes current again */
    return SC_OK;
}

/* Current scope id. O(1); no allocation. */
uint32_t sc_symbol_scope_current(const SC_SymbolTable *table)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live) {
        return SC_SCOPE_NONE; /* no table: no current scope */
    }
    return sc_symbol_current_id(st);
}

/* O(1); no allocation. Out of range ids abort the contract. */
uint32_t sc_symbol_scope_parent(const SC_SymbolTable *table,
                                uint32_t scope_id)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live || (size_t)scope_id >= st->scope_count) {
        /* Caller contract violation (header: "aborts the contract").
         * The defensive behavior is a fatal diagnostic plus the none
         * sentinel; there is no stdio abort path in this codebase. */
        sc_symbol_abort(sc_symbol_invalid_parent_message,
                        sizeof(sc_symbol_invalid_parent_message) - 1u);
        return SC_SCOPE_NONE;
    }
    return st->scopes[scope_id].parent;
}

/* O(1); no allocation. Out of range ids abort the contract. */
SC_ScopeKind sc_symbol_scope_kind(const SC_SymbolTable *table,
                                  uint32_t scope_id)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live || (size_t)scope_id >= st->scope_count) {
        /* Caller contract violation (header: "aborts the contract").
         * The defensive behavior is a fatal diagnostic plus the file
         * kind; there is no stdio abort path in this codebase. */
        sc_symbol_abort(sc_symbol_invalid_kind_message,
                        sizeof(sc_symbol_invalid_kind_message) - 1u);
        return SC_SCOPE_FILE;
    }
    return (SC_ScopeKind)st->scopes[scope_id].kind;
}

/*
 * Binds (ns, name_id) in the current scope. Expected O(1) with a worst
 * case O(bucket_count) probe; a growth adds a worst case O(n) rehash
 * (cell doubling) or O(n) array copy, both amortized O(1). Auxiliary
 * space is the growth allocation only. Every failure path returns
 * before any cell, record, or undo entry is written, so the table is
 * logically unchanged on failure.
 */
SC_Status sc_symbol_insert(SC_SymbolTable *table, SC_SymNamespace ns,
                           uint32_t name_id, SC_SymbolKind kind,
                           uint32_t type_id, uint16_t flags,
                           SC_SymbolInsertStatus *status, uint32_t *index)
{
    SC_SymbolState *st = &sc_symbol_instance;
    uint64_t hash;
    uint32_t slot;
    uint32_t first_tombstone = 0u;
    uint32_t found_slot = 0u;
    uint32_t insert_slot = 0u;
    uint32_t target_slot = 0u;
    uint32_t prev = SC_SYMBOL_INDEX_NONE;
    size_t found = SIZE_MAX;
    size_t step;
    bool have_tombstone = false;
    bool consumes_empty = false;
    SC_SymbolInsertStatus outcome = SC_SYMBOL_INSERTED;

    if (table == NULL || status == NULL || index == NULL ||
        !sc_symbol_live) {
        return SC_INVALID_ARGUMENT;
    }
    if (name_id == 0u) {
        return SC_INVALID_ARGUMENT; /* 0 means "not interned" */
    }
    if ((uint32_t)ns > (uint32_t)SC_NS_MEMBER ||
        (uint32_t)kind > (uint32_t)SC_SYMBOL_LABEL) {
        return SC_INVALID_ARGUMENT; /* outside the frozen enumerations */
    }
    if (ns == SC_NS_LABEL || ns == SC_NS_MEMBER ||
        kind == SC_SYMBOL_MEMBER || kind == SC_SYMBOL_LABEL) {
        /* Reserved until the per function and per aggregate containers
         * arrive (M6, M8); rejected honestly, never silently accepted
         * (design section 15). */
        return SC_INVALID_ARGUMENT;
    }
    if (st->symbol_count >= SC_SYMBOL_MAX_SYMBOLS) {
        return SC_LIMIT_EXCEEDED; /* the cell encoding is exhausted */
    }
    if (st->undo_count >= SC_SYMBOL_MAX_UNDOS) {
        /* Unreachable while the record cap holds (one entry per
         * insert), guarded so the uint32 undo_start stays exact. */
        return SC_LIMIT_EXCEEDED;
    }

    hash = sc_symbol_key_hash((uint32_t)ns, name_id);

    /* One scan finds an existing binding, the first tombstone of the
     * run, and the terminating empty cell. */
    slot = sc_symbol_slot(hash, st->bucket_count);
    for (step = 0u; step < st->bucket_count; ++step) {
        uint32_t encoded = st->active_buckets[slot];

        if (encoded == SC_SYMBOL_CELL_EMPTY) {
            insert_slot = slot; /* the run ends: the key is unbound */
            break;
        }
        if (encoded == SC_SYMBOL_CELL_TOMBSTONE) {
            if (!have_tombstone) {
                first_tombstone = slot;
                have_tombstone = true;
            }
        } else {
            const SC_Symbol *record = &st->symbols[encoded - 1u];

            if (record->hash == hash && record->name_id == name_id) {
                found = (size_t)(encoded - 1u);
                found_slot = slot;
                break;
            }
        }
        slot = (uint32_t)((slot + 1u) &
                          (uint32_t)(st->bucket_count - 1u));
    }
    if (found == SIZE_MAX && !have_tombstone && step == st->bucket_count) {
        /* No free cell in a full wrap: contradicts the load factor
         * invariant. Unreachable; guarded so a corrupt table cannot be
         * written past its bounds. */
        return SC_OUT_OF_MEMORY;
    }

    if (found != SIZE_MAX) {
        if (st->symbols[found].scope_id == sc_symbol_current_id(st)) {
            /* The current scope itself holds the key: the caller
             * decides legality (C23 permits a typedef redeclaration),
             * so the existing record is reported and the table is
             * unchanged. */
            *status = SC_SYMBOL_SAME_SCOPE_EXISTS;
            *index = (uint32_t)found;
            return SC_OK;
        }
        /* Shadowing: the hidden binding is recorded and restored
         * exactly on pop; the visible cell is overwritten in place,
         * so the occupied count does not change. */
        prev = (uint32_t)found;
        outcome = SC_SYMBOL_SHADOWED;
        target_slot = found_slot;
    } else {
        prev = SC_SYMBOL_INDEX_NONE; /* the key was unbound before */
        outcome = SC_SYMBOL_INSERTED;
        target_slot = have_tombstone ? first_tombstone : insert_slot;
        consumes_empty = !have_tombstone;

        /* A fresh key claims a cell, so the load factor is checked
         * BEFORE the cell is taken. The division form cannot wrap. */
        if (st->occupied + 1u >= st->bucket_count - st->bucket_count / 4u) {
            SC_Status growth = sc_symbol_grow_buckets(st);

            if (growth != SC_OK) {
                return growth; /* the active table is untouched */
            }
            /* Growth swept the tombstones and the key stayed absent
             * (only live bindings are rehashed), so the first empty
             * cell of the doubled table is the placement. */
            slot = sc_symbol_slot(hash, st->bucket_count);
            for (step = 0u; step < st->bucket_count; ++step) {
                if (st->active_buckets[slot] == SC_SYMBOL_CELL_EMPTY) {
                    break;
                }
                slot = (uint32_t)((slot + 1u) &
                                  (uint32_t)(st->bucket_count - 1u));
            }
            if (step == st->bucket_count) {
                /* Unreachable: growth leaves five eighths of the
                 * doubled table free; guarded. */
                return SC_OUT_OF_MEMORY;
            }
            target_slot = slot;
            consumes_empty = true; /* a tombstone no longer exists */
        }
    }

    /* Record and undo capacity: checked doubling before any commit, so
     * a failure leaves the logical table unchanged. */
    if (st->symbol_count == st->symbol_capacity) {
        SC_Status growth = sc_symbol_grow_symbols(st);

        if (growth != SC_OK) {
            return growth;
        }
    }
    if (st->undo_count == st->undo_capacity) {
        SC_Status growth = sc_symbol_grow_undos(st);

        if (growth != SC_OK) {
            return growth;
        }
    }

    /* Commit block: no failure is possible past this point. */
    {
        SC_Symbol *record = &st->symbols[st->symbol_count];

        record->hash = hash;
        record->name_id = name_id;
        record->type_id = type_id;
        record->scope_id = sc_symbol_current_id(st);
        record->stack_offset = 0; /* written by the frame allocator at M6 */
        record->kind = (uint16_t)kind;
        record->flags = flags; /* stored verbatim: parser semantics */
    }
    st->active_buckets[target_slot] = (uint32_t)(st->symbol_count + 1u);
    if (consumes_empty) {
        st->occupied++; /* a tombstone reuse keeps the count flat */
    }
    st->undos[st->undo_count].name_id = name_id;
    st->undos[st->undo_count].prev = prev;
    st->undos[st->undo_count].ns = (uint32_t)ns;
    st->undo_count++;
    *index = (uint32_t)st->symbol_count;
    st->symbol_count++;
    *status = outcome;
    return SC_OK;
}

/*
 * Returns the innermost visible record index for the key. Expected
 * O(1), worst case O(bucket_count); allocates nothing (it only probes
 * cells). A NULL or dead table, the not interned sentinel, or a value
 * outside the enumeration reports the none sentinel.
 */
uint32_t sc_symbol_lookup(const SC_SymbolTable *table,
                          SC_SymNamespace ns, uint32_t name_id)
{
    const SC_SymbolState *st = &sc_symbol_instance;
    uint64_t hash;
    size_t found;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live || name_id == 0u ||
        (uint32_t)ns > (uint32_t)SC_NS_MEMBER) {
        return SC_SYMBOL_INDEX_NONE;
    }
    /* A reserved namespace holds no binding by construction, and the
     * bijective key hash keeps the probe below exact for such keys,
     * so the probe simply reports the key unbound. */
    hash = sc_symbol_key_hash((uint32_t)ns, name_id);
    found = sc_symbol_find_cell(st, hash, name_id, NULL);
    return found == SIZE_MAX ? SC_SYMBOL_INDEX_NONE : (uint32_t)found;
}

/* O(1); no allocation. Invalid indices abort the contract. */
const SC_Symbol *sc_symbol_get(const SC_SymbolTable *table, uint32_t index)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live || index == SC_SYMBOL_INDEX_NONE ||
        (size_t)index >= st->symbol_count) {
        /* Caller contract violation (header: "caller error; test
         * builds assert"). The defensive behavior is a fatal
         * diagnostic plus NULL, the interner spelling pattern. */
        sc_symbol_abort(sc_symbol_invalid_index_message,
                        sizeof(sc_symbol_invalid_index_message) - 1u);
        return NULL;
    }
    return &st->symbols[index];
}

/* Number of live records, the current watermark. O(1). */
size_t sc_symbol_count(const SC_SymbolTable *table)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    return sc_symbol_live ? st->symbol_count : 0u;
}

/* Number of live scopes, the file scope included. O(1). */
size_t sc_symbol_scope_count(const SC_SymbolTable *table)
{
    const SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    return sc_symbol_live ? st->scope_count : 0u;
}

SC_Status sc_symbol_merge(SC_SymbolTable *table, uint32_t index,
                          uint32_t type_id, uint16_t flags)
{
    SC_SymbolState *st = &sc_symbol_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!sc_symbol_live) {
        return SC_INVALID_ARGUMENT;
    }
    if (index == SC_SYMBOL_INDEX_NONE ||
        (size_t)index >= st->symbol_count) {
        return SC_INVALID_ARGUMENT;
    }
    /* In place merge of the record fields the parser owns: the type
     * id (a compatible redeclaration adopts the more complete type)
     * and the flag bits (the tentative bit accumulates). Name,
     * namespace, scope, and stack offset never change here. */
    st->symbols[index].type_id = type_id;
    st->symbols[index].flags = flags;
    return SC_OK;
}
