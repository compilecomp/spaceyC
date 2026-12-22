/*
 * scstd arena: mmap-backed region allocator with strict LIFO checkpoints.
 * design.md sections 4.3-4.4; C standard.md section 39.
 *
 * Backing storage is POSIX mmap only; no malloc, no stdio, no recursion,
 * small fixed stack frames, checked arithmetic via stdckdint.h.
 *
 * Block layout (design 4.3): metadata is embedded at the start of the
 * mapping; the flexible data[] member begins at offset
 * sizeof(SC_ArenaBlock). mapping_size records the exact OS mapping
 * length. capacity = mapping_size - sizeof(SC_ArenaBlock) is the usable
 * payload span; the block bump cursor 'used' counts bytes of data[].
 *
 * The FIRST block's data[] begins with a 16-byte hidden statistics cell
 * (requested_live, trimmed_bytes) because the frozen SC_Arena struct has
 * no fields for them; the cell counts as bump space (part of used), so it
 * can never be handed out and is never overwritten. The first block is
 * never moved to the cache while the arena lives (rewind only releases
 * blocks after the mark's block; reset keeps the first block), so the
 * cell is always reachable via arena->first.
 *
 * requested_live policy (design 4.4: "payload bytes requested by
 * currently live allocations, if tracked precisely"): exact across
 * alloc/alloc_zero/trim/destroy and reset (reset clears it to zero).
 * After a rewind that releases whole blocks, their payload sums are
 * subtracted exactly; for the partial (top) block the requested sum is
 * NOT retro-adjusted because the per-allocation history would need an
 * unbounded undo stack the design forbids. requested_live after a
 * partial rewind therefore over-estimates (never under-estimates);
 * documented conservative choice, 4 lines here and in the test.
 */

#include "arena.h"

#include <sys/mman.h>
#include <unistd.h>

#include <stdckdint.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
/* NOTE: <string.h> is NOT included: -Iscstd makes it resolve to the
 * scstd string module header. memset is replaced by an explicit loop. */

#define SC_ARENA_PROT (PROT_READ | PROT_WRITE)
#define SC_ARENA_MFLAGS (MAP_PRIVATE | MAP_ANONYMOUS)

/* Default retention when retention_hint == 0: two page-grid blocks. */
#define SC_ARENA_DEFAULT_RETENTION_BLOCKS ((size_t)2u)

/* Hidden statistics cell size in the first block's data[]. */
typedef struct {
    size_t requested_live;
    size_t trimmed_bytes;
} SC_ArenaStats;

#define SC_ARENA_STATS_SIZE ((size_t)sizeof(SC_ArenaStats))

struct SC_ArenaBlock {
    struct SC_ArenaBlock *next;
    size_t capacity;     /* usable payload bytes in data[]              */
    size_t used;         /* bump cursor within data[]                  */
    size_t mapping_size; /* exact OS mapping length incl. header       */
    uint32_t flags;      /* 0 = active, 1 = cached                     */
    uint32_t reserved;   /* live requested-payload sum of this block   */
    unsigned char data[];
};

typedef struct SC_ArenaBlock SC_ArenaBlock;

/* ---- static state --------------------------------------------------- */

static size_t sc_arena_page_cached;      /* OS page size, queried once  */
static uint64_t sc_arena_cookie_counter; /* deterministic cookie source */

/* ---- helpers -------------------------------------------------------- */

static bool sc_arena_align_ok(size_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

static SC_ArenaStats *sc_arena_stats(SC_Arena *arena)
{
    return (SC_ArenaStats *)(void *)arena->first->data;
}

/* Last block of the active list (list is short; loop, no recursion). */
static SC_ArenaBlock *sc_arena_active_tail(SC_Arena *arena)
{
    SC_ArenaBlock *b = arena->first;

    while (b->next != NULL) {
        b = b->next;
    }
    return b;
}

static size_t sc_arena_retention_cap(const SC_Arena *arena)
{
    if (arena->retention_hint != 0u) {
        return arena->retention_hint;
    }
    return SC_ARENA_DEFAULT_RETENTION_BLOCKS * sc_arena_page_size();
}

/* Append one block to the active tail and account its mapping and header. */
static void sc_arena_link_block(SC_Arena *arena, SC_ArenaBlock *b,
                                bool fresh_mapping)
{
    SC_ArenaBlock *tail = sc_arena_active_tail(arena);

    tail->next = b;
    arena->current = b;
    /* A freshly mapped block grows the arena's owned mappings; a block
     * reused from the cache was never unmapped, so its mapping is
     * already counted and MUST NOT be added again. */
    if (fresh_mapping) {
        arena->reserved_bytes += b->mapping_size;
    }
    /* The inline header is consumed bump space (occupied includes it). */
    arena->used_bytes += (size_t)sizeof(SC_ArenaBlock);
    if (arena->used_bytes > arena->peak_used_bytes) {
        arena->peak_used_bytes = arena->used_bytes;
    }
}

/*
 * Map one block whose data[] capacity >= want_capacity. The mapping is
 * page-rounded; capacity absorbs the page-rounding tail so a fill can
 * reach used == capacity exactly (occupied == mapping then).
 */
static SC_ArenaBlock *sc_arena_map_block(size_t want_capacity,
                                         SC_Status *status)
{
    size_t page = sc_arena_page_size();
    size_t mapping;
    size_t tail;
    bool ovf;

    /* Capacity is the PAYLOAD size the caller wants; the mapping must
     * also cover the header. Page-rounding is applied to the whole
     * mapping, and the rounded slack is folded back into capacity so
     * a one-page request maps exactly one page (mapping == page) and
     * usable capacity == page - sizeof(SC_ArenaBlock). */
    ovf = ckd_add(&mapping, (size_t)sizeof(SC_ArenaBlock), want_capacity);
    if (!ovf) {
        size_t rem = mapping % page;

        if (rem != 0u) {
            ovf = ckd_add(&tail, mapping, page - rem);
            if (!ovf) {
                mapping = tail;
            }
        }
    }
    if (ovf) {
        *status = SC_OVERFLOW;
        return NULL;
    }

    void *raw = mmap(NULL, mapping, SC_ARENA_PROT, SC_ARENA_MFLAGS, -1, 0);

    if (raw == MAP_FAILED) {
        *status = SC_OUT_OF_MEMORY;
        return NULL;
    }

    SC_ArenaBlock *b = (SC_ArenaBlock *)raw;

    b->next = NULL;
    b->capacity = mapping - (size_t)sizeof(SC_ArenaBlock);
    b->used = 0u;
    b->mapping_size = mapping;
    b->flags = 0u;
    b->reserved = 0u;
    return b;
}

/* Push one block onto the cache head (mapping stays owned). */
static void sc_arena_cache_block(SC_Arena *arena, SC_ArenaBlock *b)
{
    b->next = arena->cache;
    b->flags = 1u;
    arena->cache = b;
}

/*
 * Take the first cached block whose capacity >= want. Unlinks, resets
 * the cursor fields and returns it, or NULL. The caller guarantees
 * want already includes alignment slack.
 */
static SC_ArenaBlock *sc_arena_cache_take(SC_Arena *arena, size_t want)
{
    SC_ArenaBlock **link = &arena->cache;
    SC_ArenaBlock *b;

    while ((b = *link) != NULL) {
        if (b->capacity >= want) {
            *link = b->next;
            b->next = NULL;
            b->flags = 0u;
            b->used = 0u;
            b->reserved = 0u;
            return b;
        }
        link = &b->next;
    }
    return NULL;
}

/* Release every cached block back to the OS. Returns bytes unmapped. */
static size_t sc_arena_release_cache(SC_Arena *arena)
{
    size_t released = 0u;
    SC_ArenaBlock *b = arena->cache;

    arena->cache = NULL;
    while (b != NULL) {
        SC_ArenaBlock *next = b->next;

        released += b->mapping_size;
        arena->reserved_bytes -= b->mapping_size;
        (void)munmap(b, b->mapping_size);
        b = next;
    }
    if (arena->first != NULL) {
        sc_arena_stats(arena)->trimmed_bytes += released;
    }
    return released;
}

size_t sc_arena_page_size(void)
{
    if (sc_arena_page_cached == 0u) {
        long ps = sysconf(_SC_PAGESIZE);

        sc_arena_page_cached = (ps > 0) ? (size_t)ps : (size_t)4096u;
    }
    return sc_arena_page_cached;
}

/* ---- init / destroy -------------------------------------------------- */

SC_Status sc_arena_init(SC_Arena *arena, size_t initial_block_hint,
                        size_t retention_hint)
{
    size_t page;
    size_t first_cap;
    SC_ArenaBlock *first;
    SC_Status st = SC_OK;

    if (arena == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    arena->first = NULL;
    arena->current = NULL;
    arena->cache = NULL;
    arena->next_block_hint = 0u;
    arena->retention_hint = retention_hint;
    arena->used_bytes = 0u;
    arena->reserved_bytes = 0u;
    arena->peak_used_bytes = 0u;
    arena->arena_cookie = 0u;
    arena->next_mark_serial = 1u; /* 0 is the "no active mark" sentinel */
    arena->active_mark_serial = 0u;
    arena->generation = 0u;
    arena->last_status = SC_OK;

    page = sc_arena_page_size();
    /* The hint is the payload capacity wanted. map_block adds the
     * header and page-rounds, so to get a ONE-PAGE mapping the hint
     * must be page - sizeof(header) (the capacity that maps exactly
     * one page); a full page hint would round the header overflow up
     * to a second page. Hints below that are floored to it. */
    {
        size_t one_page_payload = page - (size_t)sizeof(SC_ArenaBlock);

        first_cap = (initial_block_hint != 0u) ? initial_block_hint
                                              : one_page_payload;
        if (first_cap < one_page_payload) {
            first_cap = one_page_payload;
        }
    }

    first = sc_arena_map_block(first_cap, &st);
    if (first == NULL) {
        arena->last_status = st;
        return st; /* destroy() stays safe: no mapping exists yet */
    }

    /* Deterministic cookie: mapping address mixed with a stable counter. */
    {
        uintptr_t addr = (uintptr_t)(void *)first;
        uint64_t counter = ++sc_arena_cookie_counter;
        uint64_t hi = (uint64_t)(addr >> 32);
        uint64_t lo = (uint64_t)(addr & 0xffffffffu);

        arena->arena_cookie = (hi * 0x9e3779b97f4a7c15ull)
                            ^ (lo * 0xc2b2ae3d27d4eb4full)
                            ^ (counter * 0x165667b19e3779f9ull);
        if (arena->arena_cookie == 0u) {
            arena->arena_cookie = 0x9e3779b97f4a7c15ull;
        }
    }

    arena->first = first;
    arena->current = first;

    /* Hidden statistics cell: bump space, never handed out. */
    first->used = SC_ARENA_STATS_SIZE;
    sc_arena_stats(arena)->requested_live = 0u;
    sc_arena_stats(arena)->trimmed_bytes = 0u;

    /* Geometric growth hint, page-rounded, saturating. */
    {
        size_t doubled;
        size_t rem;

        if (ckd_mul(&doubled, first_cap, 2u) || doubled > (SIZE_MAX - page)) {
            doubled = first_cap; /* saturate: never shrink below current */
        }
        rem = doubled % page;
        if (rem != 0u && !ckd_add(&doubled, doubled, page - rem)) {
            /* rounded up */
        }
        arena->next_block_hint = (doubled > first_cap) ? doubled : first_cap;
    }

    arena->used_bytes = SC_ARENA_STATS_SIZE
                      + (size_t)sizeof(SC_ArenaBlock);
    arena->reserved_bytes = first->mapping_size;
    arena->peak_used_bytes = arena->used_bytes;
    arena->last_status = SC_OK;
    return SC_OK;
}

void sc_arena_destroy(SC_Arena *arena)
{
    if (arena == NULL) {
        return;
    }

    /* Active list first (includes any partially initialized state). */
    SC_ArenaBlock *b = arena->first;

    while (b != NULL) {
        SC_ArenaBlock *next = b->next;

        (void)munmap(b, b->mapping_size);
        b = next;
    }
    arena->first = NULL;
    arena->current = NULL;

    b = arena->cache;
    while (b != NULL) {
        SC_ArenaBlock *next = b->next;

        (void)munmap(b, b->mapping_size);
        b = next;
    }
    arena->cache = NULL;

    arena->used_bytes = 0u;
    arena->reserved_bytes = 0u;
    arena->arena_cookie = 0u;
    arena->active_mark_serial = 0u;
}

/* ---- allocation ------------------------------------------------------ */

/*
 * Try to place size/alignment into block b. On success sets *out to the
 * payload pointer, updates cursors and statistics, returns true.
 * All arithmetic is checked; alignment is validated by the caller.
 */
static bool sc_arena_place(SC_Arena *arena, SC_ArenaBlock *b, size_t size,
                          size_t alignment, void **out)
{
    uintptr_t base = (uintptr_t)(void *)b->data;
    uintptr_t addr;
    uintptr_t aligned;
    uintptr_t end;
    size_t pad;
    size_t new_used;

    if (ckd_add(&addr, base, b->used)) {
        return false;
    }
    if (alignment > 1u) {
        uintptr_t rem = addr & (alignment - 1u);

        pad = (rem != 0u) ? alignment - (size_t)rem : 0u;
    } else {
        pad = 0u;
    }
    if (ckd_add(&aligned, addr, pad)) {
        return false;
    }
    if (ckd_add(&end, aligned, size)) {
        return false;
    }
    if (end - base > b->capacity) {
        return false; /* does not fit in this block */
    }
    new_used = (size_t)(end - base);

    arena->used_bytes += new_used - b->used; /* includes alignment pad */
    b->used = new_used;

    /* Per-block requested-payload sum (u32, saturating). */
    {
        uint64_t sum = (uint64_t)b->reserved + (uint64_t)size;

        b->reserved = (sum > UINT32_MAX) ? UINT32_MAX : (uint32_t)sum;
    }
    sc_arena_stats(arena)->requested_live += size;
    if (arena->used_bytes > arena->peak_used_bytes) {
        arena->peak_used_bytes = arena->used_bytes;
    }

    *out = (void *)(uintptr_t)aligned;
    return true;
}

/*
 * Acquire a block able to hold (size + alignment slack): reuse an
 * adequate cached block first, else map a new one (dedicated size for
 * large requests), applying the release-cold-cache-and-retry-once rule
 * on mapping failure. Returns the linked, current block or NULL.
 */
static SC_ArenaBlock *sc_arena_acquire(SC_Arena *arena, size_t size,
                                       size_t alignment)
{
    size_t want;
    SC_ArenaBlock *b;

    if (ckd_add(&want, size, alignment)) {
        arena->last_status = SC_OVERFLOW;
        return NULL;
    }

    b = sc_arena_cache_take(arena, want);
    if (b != NULL) {
        sc_arena_link_block(arena, b, false);
        return b;
    }

    /* New mapping: geometric hint, or a dedicated block for big asks. */
    {
        size_t page = sc_arena_page_size();
        size_t cap = (want > arena->next_block_hint) ? want
                                                     : arena->next_block_hint;
        SC_Status st = SC_OK;
        SC_ArenaBlock *fresh = sc_arena_map_block(cap, &st);

        if (fresh == NULL && st == SC_OUT_OF_MEMORY) {
            /* Pressure: drop every cached block, retry the map once. */
            (void)sc_arena_release_cache(arena);
            fresh = sc_arena_map_block(cap, &st);
        }
        if (fresh == NULL) {
            arena->last_status = st;
            return NULL;
        }

        if (cap == arena->next_block_hint) {
            /* Geometric growth for the next miss, saturating. */
            size_t doubled;

            if (ckd_mul(&doubled, arena->next_block_hint, 2u)) {
                doubled = arena->next_block_hint;
            } else {
                size_t rem = doubled % page;

                if (rem != 0u) {
                    (void)ckd_add(&doubled, doubled, page - rem);
                }
            }
            if (doubled > arena->next_block_hint) {
                arena->next_block_hint = doubled;
            }
        }
        sc_arena_link_block(arena, fresh, true);
        return fresh;
    }
}

void *sc_arena_alloc(SC_Arena *arena, size_t size, size_t alignment)
{
    void *out = NULL;

    if (arena == NULL || !sc_arena_align_ok(alignment)) {
        if (arena != NULL) {
            arena->last_status = SC_INVALID_ARGUMENT;
        }
        return NULL;
    }
    if (size == 0u) {
        arena->last_status = SC_OK; /* NULL + SC_OK, no storage consumed */
        return NULL;
    }
    if (arena->first == NULL) {
        /* Failed init (or destroyed): keep the recorded failure status. */
        if (arena->last_status == SC_OK) {
            arena->last_status = SC_ERROR;
        }
        return NULL;
    }

    /* Fast path: current block. */
    if (!sc_arena_place(arena, arena->current, size, alignment, &out)) {
        SC_ArenaBlock *b = sc_arena_acquire(arena, size, alignment);

        if (b == NULL) {
            return NULL; /* last_status already set (OOM or OVERFLOW) */
        }
        if (!sc_arena_place(arena, b, size, alignment, &out)) {
            /* Block guaranteed >= size + alignment slack; unreachable. */
            arena->last_status = SC_ERROR;
            return NULL;
        }
    }
    arena->last_status = SC_OK;
    return out;
}

void *sc_arena_alloc_zero(SC_Arena *arena, size_t size, size_t alignment)
{
    void *p = sc_arena_alloc(arena, size, alignment);

    if (p != NULL) {
        /* Clear exactly the payload, never padding or neighbors. The
         * loop avoids <string.h>, which -Iscstd would shadow. */
        unsigned char *bytes = (unsigned char *)p;
        size_t i;

        for (i = 0u; i < size; ++i) {
            bytes[i] = 0u;
        }
    }
    return p;
}

/* ---- checkpoints ------------------------------------------------------ */

static bool sc_arena_mark_valid(const SC_Arena *arena,
                                const SC_ArenaMark *mark)
{
    return arena->first != NULL
        && mark->arena_cookie == arena->arena_cookie
        && mark->generation == arena->generation
        && mark->serial != 0u
        && mark->serial == arena->active_mark_serial;
}

SC_ArenaMark sc_arena_mark(SC_Arena *arena)
{
    SC_ArenaMark dead;

    dead.block = NULL;
    dead.offset = 0u;
    dead.arena_cookie = 0u;
    dead.serial = 0u;
    dead.parent_serial = 0u;
    dead.generation = 0u;

    if (arena == NULL || arena->first == NULL || arena->arena_cookie == 0u) {
        if (arena != NULL) {
            arena->last_status = SC_INVALID_ARGUMENT;
        }
        return dead; /* uninitialized arena: rejected, serial 0 */
    }
    if (arena->next_mark_serial == UINT64_MAX) {
        /* Serial exhaustion: reported, never wrapped. */
        arena->last_status = SC_LIMIT_EXCEEDED;
        return dead;
    }

    {
        SC_ArenaMark m;

        m.block = arena->current;
        m.offset = arena->current->used;
        m.arena_cookie = arena->arena_cookie;
        m.serial = arena->next_mark_serial;
        m.parent_serial = arena->active_mark_serial;
        m.generation = arena->generation;
        arena->active_mark_serial = arena->next_mark_serial;
        arena->next_mark_serial += 1u;
        arena->last_status = SC_OK;
        return m;
    }
}

SC_Status sc_arena_rewind(SC_Arena *arena, SC_ArenaMark mark)
{
    SC_ArenaBlock *released;

    if (arena == NULL || !sc_arena_mark_valid(arena, &mark)) {
        if (arena != NULL) {
            arena->last_status = SC_INVALID_ARGUMENT;
        }
        return SC_INVALID_ARGUMENT;
    }

    /* Release every block after the mark's block to the cache. */
    released = mark.block->next;
    mark.block->next = NULL;
    while (released != NULL) {
        SC_ArenaBlock *next = released->next;

        arena->used_bytes -= released->used + (size_t)sizeof(SC_ArenaBlock);
        /* Exact release of whole-block payload requests (see header). */
        sc_arena_stats(arena)->requested_live -= released->reserved;
        released->reserved = 0u;
        released->used = 0u;
        sc_arena_cache_block(arena, released);
        released = next;
    }

    /* Restore the captured position in the mark's own block. */
    arena->used_bytes -= mark.block->used - mark.offset;
    mark.block->used = mark.offset;
    arena->current = mark.block;
    arena->active_mark_serial = mark.parent_serial;
    arena->last_status = SC_OK;
    return SC_OK;
}

SC_Status sc_arena_commit(SC_Arena *arena, SC_ArenaMark mark)
{
    if (arena == NULL || !sc_arena_mark_valid(arena, &mark)) {
        if (arena != NULL) {
            arena->last_status = SC_INVALID_ARGUMENT;
        }
        return SC_INVALID_ARGUMENT;
    }
    arena->active_mark_serial = mark.parent_serial;
    arena->last_status = SC_OK;
    return SC_OK;
}

void sc_arena_reset(SC_Arena *arena)
{
    SC_ArenaBlock *b;

    if (arena == NULL || arena->first == NULL) {
        return;
    }

    /* Everything after the first block becomes reusable. */
    b = arena->first->next;
    arena->first->next = NULL;
    while (b != NULL) {
        SC_ArenaBlock *next = b->next;

        b->used = 0u;
        b->reserved = 0u;
        b->flags = 0u;
        b->next = NULL;
        sc_arena_cache_block(arena, b);
        b = next;
    }

    arena->current = arena->first;
    arena->first->used = SC_ARENA_STATS_SIZE;
    arena->first->reserved = 0u;

    /* Region reset does not clear memory (C std 39.2/39.5). */
    arena->used_bytes = SC_ARENA_STATS_SIZE + (size_t)sizeof(SC_ArenaBlock);
    sc_arena_stats(arena)->requested_live = 0u;

    arena->generation += 1u;   /* invalidates every outstanding mark  */
    arena->active_mark_serial = 0u;
    arena->last_status = SC_OK;
}

size_t sc_arena_trim(SC_Arena *arena)
{
    if (arena == NULL || arena->first == NULL) {
        return 0u;
    }

    /*
     * Cached blocks are inactive by construction (never referenced by a
     * live allocation or checkpoint: those stay on the active list), so
     * only cached blocks are candidates. Keep the most recently cached
     * blocks until the retention preference is exceeded, then return the
     * colder tail to the OS.
     */
    size_t cap = sc_arena_retention_cap(arena);
    size_t kept = 0u;
    size_t trimmed = 0u;
    SC_ArenaBlock **link = &arena->cache;

    while (*link != NULL) {
        SC_ArenaBlock *b = *link;

        if (kept + b->mapping_size <= cap
            || (kept == 0u && b->mapping_size > cap)) {
            /* Retain: fits, or it is the single retained oversized block. */
            kept += b->mapping_size;
            link = &b->next;
        } else {
            SC_ArenaBlock *victim = b;
            SC_ArenaBlock *next = b->next;

            *link = next;
            trimmed += victim->mapping_size;
            arena->reserved_bytes -= victim->mapping_size;
            (void)munmap(victim, victim->mapping_size);
            b = next;
        }
    }
    sc_arena_stats(arena)->trimmed_bytes += trimmed;
    return trimmed;
}

/* ---- statistics ------------------------------------------------------- */

size_t sc_arena_requested_live_bytes(const SC_Arena *arena)
{
    if (arena == NULL || arena->first == NULL) {
        return 0u;
    }
    return ((const SC_ArenaStats *)(const void *)arena->first->data)
        ->requested_live;
}

size_t sc_arena_occupied_bytes(const SC_Arena *arena)
{
    return (arena == NULL) ? 0u : arena->used_bytes;
}

size_t sc_arena_reserved_bytes(const SC_Arena *arena)
{
    return (arena == NULL) ? 0u : arena->reserved_bytes;
}

size_t sc_arena_peak_used_bytes(const SC_Arena *arena)
{
    return (arena == NULL) ? 0u : arena->peak_used_bytes;
}

size_t sc_arena_trimmed_bytes(const SC_Arena *arena)
{
    if (arena == NULL || arena->first == NULL) {
        return 0u;
    }
    return ((const SC_ArenaStats *)(const void *)arena->first->data)
        ->trimmed_bytes;
}
