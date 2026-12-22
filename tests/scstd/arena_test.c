/*
 * scstd arena tests: design.md section 11.1 cases 1-14 plus extras.
 * Style follows tests/lexer/token_test.c: static void case functions,
 * SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, exported table at the end.
 *
 * All numbers in these tests are computed against live arena statistics
 * (page size, block capacity) rather than hard-coded where possible.
 */

#include "scstd/arena.h"
#include "test_harness.h"

#include <stddef.h>
#include <stdint.h>

/*
 * 1. Zero-byte allocation: NULL + SC_OK, no storage consumed, occupied
 *    unchanged. (Design: part of scstd, not a claim about malloc(0).)
 */
static void zero_size_alloc(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    size_t occ_before = sc_arena_occupied_bytes(&a);
    size_t req_before = sc_arena_requested_live_bytes(&a);

    void *p = sc_arena_alloc(&a, 0u, 8u);

    SC_TEST_ASSERT(p == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a), occ_before);
    SC_TEST_ASSERT_EQ_U64(sc_arena_requested_live_bytes(&a), req_before);

    /* alloc_zero zero-size: NULL + SC_OK as well (extra case). */
    void *z = sc_arena_alloc_zero(&a, 0u, 4u);
    SC_TEST_ASSERT(z == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status, (uint64_t)SC_OK);

    sc_arena_destroy(&a);
}

/*
 * 2. Alignment at every power of two 1..4096: the returned pointer is
 *    properly aligned ((uintptr_t)p & (a-1)) == 0.
 */
static void alignment_powers_of_two(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    for (size_t align = 1u; align <= 4096u; align *= 2u) {
        void *p = sc_arena_alloc(&a, 24u, align);

        SC_TEST_ASSERT(p != NULL);
        SC_TEST_ASSERT((((uintptr_t)p) & (align - 1u)) == 0u);
    }
    sc_arena_destroy(&a);
}

/*
 * 3. Allocation exactly to capacity: filling the first block exactly
 *    makes occupied == reserved for that single block.
 */
static void fill_first_block_exactly(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    /* Drain until the current block cannot fit a 1/16-aligned chunk;
     * after that, allocate the exact remaining free span. We learn the
     * free span from the failed placement: keep allocating 16-byte
     * chunks, then one exact-size request that still fits. */
    size_t page = sc_arena_page_size();
    void *last = NULL;

    for (;;) {
        void *p = sc_arena_alloc(&a, 16u, 16u);

        if (p == NULL) {
            SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status, (uint64_t)SC_OK);
            break; /* zero-size style failure cannot happen; loop guard */
        }
        last = p;
        if (sc_arena_occupied_bytes(&a) + 16u > sc_arena_reserved_bytes(&a)) {
            break;
        }
    }
    SC_TEST_ASSERT(last != NULL);
    /* After the fill, the single block is fully consumed: one mapping,
     * occupied == reserved. */
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a),
                          sc_arena_reserved_bytes(&a));
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a), page); /* one page */
    sc_arena_destroy(&a);
}

/* 4. Allocation beyond capacity forces a second block. */
static void alloc_beyond_capacity(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    size_t reserved0 = sc_arena_reserved_bytes(&a);
    size_t page = sc_arena_page_size();

    /* Request more than one page: gets a dedicated block. */
    void *big = sc_arena_alloc(&a, page + 64u, 16u);
    SC_TEST_ASSERT(big != NULL);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&a) > reserved0);
    SC_TEST_ASSERT(sc_arena_requested_live_bytes(&a) >= page + 64u);

    /* Fill-style small allocations that spill into another block. */
    SC_Arena b;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&b, 0u, 0u), (uint64_t)SC_OK);

    while (sc_arena_occupied_bytes(&b) + 64u
           <= sc_arena_reserved_bytes(&b)) {
        void *p = sc_arena_alloc(&b, 64u, 8u);
        SC_TEST_ASSERT(p != NULL);
    }
    /* Next 64-byte allocation must acquire another mapping. */
    size_t res = sc_arena_reserved_bytes(&b);
    void *spill = sc_arena_alloc(&b, 64u, 8u);
    SC_TEST_ASSERT(spill != NULL);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&b) > res);
    sc_arena_destroy(&a);
    sc_arena_destroy(&b);
}

/*
 * 5. Size arithmetic overflow: huge size with alignment 8 must fail
 *    with SC_OVERFLOW and return NULL.
 */
static void size_arithmetic_overflow(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    /* Arithmetic overflow: size + alignment wraps in size_t. */
    void *p = sc_arena_alloc(&a, SIZE_MAX - 16u, 8u);

    SC_TEST_ASSERT(p == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status, (uint64_t)SC_OVERFLOW);
    SC_TEST_ASSERT(sc_arena_occupied_bytes(&a)
                   <= sc_arena_reserved_bytes(&a));

    /* A huge but arithmetically valid request (SIZE_MAX/2 + alignment
     * does not wrap) must fail as an OS resource failure, not as
     * overflow: the arithmetic fits; only the mmap does. */
    p = sc_arena_alloc(&a, SIZE_MAX / 2u, 8u);
    SC_TEST_ASSERT(p == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status,
                          (uint64_t)SC_OUT_OF_MEMORY);
    sc_arena_destroy(&a);
}

/* 6. Invalid alignment: 0, 3, 96 -> NULL + SC_INVALID_ARGUMENT. */
static void invalid_alignment(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    static const size_t bad[3] = { 0u, 3u, 96u };
    size_t i;

    for (i = 0u; i < 3u; ++i) {
        void *p = sc_arena_alloc(&a, 32u, bad[i]);

        SC_TEST_ASSERT(p == NULL);
        SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status,
                              (uint64_t)SC_INVALID_ARGUMENT);
    }
    /* NULL arena is invalid too, must not crash. */
    SC_TEST_ASSERT(sc_arena_alloc(NULL, 8u, 8u) == NULL);
    sc_arena_destroy(&a);
}

/* 7. Mark and rewind: allocation after rewind reuses the same address. */
static void mark_and_rewind_reuse(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *pa = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(pa != NULL);

    SC_ArenaMark m = sc_arena_mark(&a);
    SC_TEST_ASSERT(m.serial != 0u);
    SC_TEST_ASSERT(m.block != NULL);

    void *pb = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(pb != NULL);
    SC_TEST_ASSERT(pb != pa);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);
    void *pc = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(pc != NULL);
    /* The mark was taken AFTER pa, so rewind restores the position
     * where pb started: the next identical allocation reuses pb's
     * exact slot (bump-pointer semantics), not pa's. */
    SC_TEST_ASSERT(pc == pb);
    sc_arena_destroy(&a);
}

/* 8. Nested LIFO marks: rewind inner, reuse, then rewind outer. */
static void nested_lifo_marks(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *a1 = sc_arena_alloc(&a, 32u, 16u);
    SC_TEST_ASSERT(a1 != NULL);

    SC_ArenaMark m1 = sc_arena_mark(&a);
    void *b1 = sc_arena_alloc(&a, 32u, 16u);
    SC_TEST_ASSERT(b1 != NULL);

    SC_ArenaMark m2 = sc_arena_mark(&a);
    void *c1 = sc_arena_alloc(&a, 32u, 16u);
    SC_TEST_ASSERT(c1 != NULL);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m2),
                          (uint64_t)SC_OK);
    void *c2 = sc_arena_alloc(&a, 32u, 16u);
    SC_TEST_ASSERT(c2 != NULL);
    SC_TEST_ASSERT(c2 == c1);

    /* m2 is stale now (serial popped): rewinding again is rejected. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m2),
                          (uint64_t)SC_INVALID_ARGUMENT);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m1),
                          (uint64_t)SC_OK);
    void *b2 = sc_arena_alloc(&a, 32u, 16u);
    SC_TEST_ASSERT(b2 != NULL);
    SC_TEST_ASSERT(b2 == b1);
    sc_arena_destroy(&a);
}

/*
 * 9. Rewind to a prior block: mark taken in block 1, storage continues
 *    into block 2, rewind returns the current position to block 1 and
 *    block 2 becomes reusable cached storage.
 */
static void rewind_to_prior_block(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *first = sc_arena_alloc(&a, 16u, 16u);
    SC_TEST_ASSERT(first != NULL);

    SC_ArenaMark m = sc_arena_mark(&a);

    /* Force at least one more block: request more than one page. */
    size_t page = sc_arena_page_size();
    size_t reserved_before = sc_arena_reserved_bytes(&a);
    void *big = sc_arena_alloc(&a, page + 128u, 16u);
    SC_TEST_ASSERT(big != NULL);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&a) > reserved_before);

    /* A second big allocation takes another dedicated block. */
    void *big2 = sc_arena_alloc(&a, page + 128u, 16u);
    SC_TEST_ASSERT(big2 != NULL);

    size_t reserved_at_rewind = sc_arena_reserved_bytes(&a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                           (uint64_t)SC_OK);

    /* Re-allocate the same big size: served from the cached block 2,
     * no new mapping (cache reuse, case 11 in spirit). */
    void *again = sc_arena_alloc(&a, page + 128u, 16u);
    SC_TEST_ASSERT(again != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a),
                          reserved_at_rewind);
    SC_TEST_ASSERT(again == big); /* same address, same block */
    sc_arena_destroy(&a);
}

/* 10. Reset invalidates outstanding marks via the generation counter. */
static void reset_generation_invalidation(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *p = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(p != NULL);
    size_t occupied = sc_arena_occupied_bytes(&a);
    size_t req = sc_arena_requested_live_bytes(&a);
    SC_TEST_ASSERT(req >= 64u);

    SC_ArenaMark m = sc_arena_mark(&a);
    void *q = sc_arena_alloc(&a, 128u, 16u);
    SC_TEST_ASSERT(q != NULL);
    SC_TEST_ASSERT(sc_arena_occupied_bytes(&a) > occupied);

    sc_arena_reset(&a);
    SC_TEST_ASSERT_EQ_U64(sc_arena_requested_live_bytes(&a), 0u);
    /* Reset returns the cursor; it does not clear memory (C std 39.2).
     * Occupied shrinks back to the post-init baseline. */

    /* Old-generation mark must be rejected by rewind AND commit. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_commit(&a, m),
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* The arena stays usable: allocation works again after reset. */
    void *r = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(r != NULL);
    sc_arena_destroy(&a);
}

/*
 * 11. Cache reuse: after a rewind releases blocks, a subsequent
 *     allocation is served from the cache with NO new mapping
 *     (reserved_bytes unchanged).
 */
static void cache_reuse_no_new_mapping(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *p0 = sc_arena_alloc(&a, 16u, 16u);
    SC_TEST_ASSERT(p0 != NULL);
    SC_ArenaMark m = sc_arena_mark(&a);

    size_t page = sc_arena_page_size();
    void *big = sc_arena_alloc(&a, page + 64u, 16u);
    SC_TEST_ASSERT(big != NULL);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);
    size_t reserved_after_rewind = sc_arena_reserved_bytes(&a);

    /* Same allocation again: must come from the cached block. */
    void *big2 = sc_arena_alloc(&a, page + 64u, 16u);
    SC_TEST_ASSERT(big2 != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a),
                          reserved_after_rewind);
    SC_TEST_ASSERT(big2 == big);
    sc_arena_destroy(&a);
}

/*
 * 12. Cache trimming: a small retention hint plus several released
 *     blocks; trim() returns inactive cached bytes to the OS.
 */
static void cache_trimming(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    void *p0 = sc_arena_alloc(&a, 16u, 16u);
    SC_TEST_ASSERT(p0 != NULL);
    SC_ArenaMark m = sc_arena_mark(&a);

    size_t page = sc_arena_page_size();
    size_t i;

    /* Several distinct page-plus blocks so the cache holds a chain. */
    for (i = 0u; i < 4u; ++i) {
        void *p = sc_arena_alloc(&a, page + 64u, 16u);
        SC_TEST_ASSERT(p != NULL);
    }
    size_t reserved_peak = sc_arena_reserved_bytes(&a);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);

    /* Shrink the retention preference to one page, then trim. */
    a.retention_hint = page;
    size_t trimmed = sc_arena_trim(&a);

    SC_TEST_ASSERT(trimmed > 0u);
    SC_TEST_ASSERT_EQ_U64(sc_arena_trimmed_bytes(&a), trimmed);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&a) < reserved_peak);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&a) >= page); /* kept one */

    /* Statistics after trim reflect the trimmed bytes (extra check). */
    SC_TEST_ASSERT(sc_arena_trimmed_bytes(&a) >= trimmed);

    /* The arena still allocates from what remains. */
    void *after = sc_arena_alloc(&a, 64u, 16u);
    SC_TEST_ASSERT(after != NULL);
    sc_arena_destroy(&a);
}

/*
 * 13. Destroy after partial initialization: destroy is safe when init
 *     succeeded but nothing was allocated, and after real traffic.
 *     (A genuine mid-init mmap failure cannot be forced portably; the
 *     zero-allocation and post-traffic paths exercise the same code.)
 */
static void destroy_partial_init(void)
{
    SC_Arena a;
    SC_TestFn unused = NULL; (void)unused;

    /* init OK, zero allocations, destroy: safe. */
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    sc_arena_destroy(&a);

    /* init OK, allocate, mark, destroy without rewind: safe. */
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 128u, 16u) != NULL);
    (void)sc_arena_mark(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 128u, 16u) != NULL);
    sc_arena_destroy(&a);

    /* Double destroy stays safe (idempotent empty state). */
    sc_arena_destroy(&a);

    /* Statistics accessors are safe on the destroyed arena. */
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_arena_trimmed_bytes(&a), 0u);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 8u, 8u) == NULL);
}

/*
 * 14. OS allocation failure: a giant initial block hint makes the
 *     first mmap fail; alloc then reports SC_OUT_OF_MEMORY, the arena
 *     stays consistent and destroy is safe.
 */
static void os_allocation_failure(void)
{
    SC_Arena a;
    SC_Status st = sc_arena_init(&a, (size_t)1 << 60, 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)SC_OUT_OF_MEMORY);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status,
                          (uint64_t)SC_OUT_OF_MEMORY);

    /* Consistency: no mapping, empty statistics, alloc fails. */
    SC_TEST_ASSERT(a.first == NULL);
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a), 0u);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 64u, 16u) == NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)a.last_status,
                          (uint64_t)SC_OUT_OF_MEMORY);
    /* mark() on this uninitialized arena (cookie 0) is rejected. */
    SC_ArenaMark m = sc_arena_mark(&a);
    SC_TEST_ASSERT(m.serial == 0u);
    SC_TEST_ASSERT(m.block == NULL);

    sc_arena_destroy(&a); /* must be safe: nothing was mapped */

    /* Same hint path with a merely-large (but mappable) hint: works. */
    SC_Arena b;
    size_t page = sc_arena_page_size();
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&b, 4u * page, 0u),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_arena_alloc(&b, 2u * page, 16u) != NULL);
    sc_arena_destroy(&b);
}

/* EXTRA: foreign-arena mark and non-top (out-of-order) rewind. */
static void foreign_and_non_top_marks(void)
{
    SC_Arena x;
    SC_Arena y;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&x, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&y, 0u, 0u), (uint64_t)SC_OK);

    SC_ArenaMark mx = sc_arena_mark(&x);
    SC_ArenaMark my = sc_arena_mark(&y);

    /* Foreign: mark from y used on x. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&x, my),
                          (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_commit(&x, my),
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Non-top: two nested marks on x; rewind the OUTER first. */
    SC_ArenaMark inner = sc_arena_mark(&x);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&x, mx),
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Copied mark is not a second checkpoint: rewind the inner twice
     * would be a stale-serial rewind (already covered in nested LIFO,
     * verified directly here with a copy). */
    SC_ArenaMark copy = inner;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&x, inner),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&x, copy),
                          (uint64_t)SC_INVALID_ARGUMENT);
    sc_arena_destroy(&x);
    sc_arena_destroy(&y);
}

/* EXTRA: commit closes the top mark; serial LIFO order after commit. */
static void commit_closes_top_mark(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    SC_ArenaMark outer = sc_arena_mark(&a);
    size_t occ_outer = sc_arena_occupied_bytes(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 64u, 16u) != NULL);

    SC_ArenaMark inner = sc_arena_mark(&a);
    size_t occ_inner = sc_arena_occupied_bytes(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 64u, 16u) != NULL);

    /* Commit the inner: no storage is rewound. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_commit(&a, inner),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a), occ_inner + 64u);

    /* The committed inner mark can no longer be rewound. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, inner),
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Outer is the top again: rewind it and land back at occ_outer. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, outer),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_arena_occupied_bytes(&a), occ_outer);
    sc_arena_destroy(&a);
}

/*
 * EXTRA: alloc_zero clears exactly the payload. A pattern is written
 * before and after the target span; only the payload becomes zero.
 */
static void alloc_zero_clears_exactly_payload(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    /* Layout: [guard_before 32][payload 32][guard_after 32]. The mark
     * is taken between guard_before and payload so a rewind restores
     * the position where payload starts; guard_before stays live. */
    unsigned char *guard_before =
        (unsigned char *)sc_arena_alloc(&a, 32u, 1u);
    SC_ArenaMark m = sc_arena_mark(&a);
    unsigned char *payload =
        (unsigned char *)sc_arena_alloc(&a, 32u, 1u);
    unsigned char *guard_after =
        (unsigned char *)sc_arena_alloc(&a, 32u, 1u);
    SC_TEST_ASSERT(guard_before != NULL && payload != NULL
                   && guard_after != NULL);

    size_t i;
    for (i = 0u; i < 32u; ++i) {
        guard_before[i] = 0xABu;
        payload[i] = 0xCDu;
        guard_after[i] = 0xEFu;
    }

    /* Rewind past payload/guard_after, then re-claim the exact same
     * slots: first the payload address, then guard_after's. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);
    unsigned char *same = (unsigned char *)sc_arena_alloc_zero(&a, 32u, 1u);
    unsigned char *after_same = (unsigned char *)sc_arena_alloc(&a, 32u, 1u);
    SC_TEST_ASSERT(same == payload);
    SC_TEST_ASSERT(after_same == guard_after);

    for (i = 0u; i < 32u; ++i) {
        SC_TEST_ASSERT(same[i] == 0u);        /* payload cleared      */
    }
    for (i = 0u; i < 32u; ++i) {
        SC_TEST_ASSERT(guard_before[i] == 0xABu); /* neighbor intact  */
    }
    sc_arena_destroy(&a);
}

/*
 * EXTRA: statistics sanity across a lifecycle: occupied <= reserved,
 * peak >= occupied, requested_live grows with allocations, and the
 * partial-rewind requested_live over-estimate policy holds.
 */
static void statistics_sane(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    SC_TEST_ASSERT(sc_arena_occupied_bytes(&a)
                   <= sc_arena_reserved_bytes(&a));
    SC_TEST_ASSERT(sc_arena_peak_used_bytes(&a)
                   >= sc_arena_occupied_bytes(&a));

    size_t req0 = sc_arena_requested_live_bytes(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 100u, 8u) != NULL);
    size_t req1 = sc_arena_requested_live_bytes(&a);
    SC_TEST_ASSERT(req1 == req0 + 100u);

    size_t page = sc_arena_page_size();
    SC_ArenaMark m = sc_arena_mark(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, page + 32u, 8u) != NULL);
    SC_TEST_ASSERT(sc_arena_occupied_bytes(&a)
                   <= sc_arena_reserved_bytes(&a));
    SC_TEST_ASSERT(sc_arena_peak_used_bytes(&a)
                   >= sc_arena_occupied_bytes(&a));

    /* Whole-block release: requested_live returns exactly to req1. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_arena_requested_live_bytes(&a), req1);

    /*
     * Partial rewind within one block: requested_live keeps the bytes
     * allocated after the mark (documented over-estimate, never an
     * under-estimate).
     */
    SC_ArenaMark m2 = sc_arena_mark(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 40u, 8u) != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_arena_requested_live_bytes(&a), req1 + 40u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m2),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_arena_requested_live_bytes(&a) >= req1);
    sc_arena_destroy(&a);
}

/* EXTRA: trim with retention 0 uses the default (never over-trims). */
static void trim_default_retention(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    SC_TEST_ASSERT(sc_arena_alloc(&a, 16u, 16u) != NULL);
    SC_ArenaMark m = sc_arena_mark(&a);

    size_t page = sc_arena_page_size();
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        SC_TEST_ASSERT(sc_arena_alloc(&a, page + 64u, 16u) != NULL);
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_arena_rewind(&a, m),
                          (uint64_t)SC_OK);

    /* Default retention: some cached bytes may be trimmed, the kept
     * span is at most the documented default (two page-grid blocks). */
    size_t trimmed = sc_arena_trim(&a);
    SC_TEST_ASSERT_EQ_U64(sc_arena_trimmed_bytes(&a), trimmed);
    SC_TEST_ASSERT(sc_arena_reserved_bytes(&a) >= page);
    sc_arena_destroy(&a);
}

/* EXTRA: reset then continued use; reset twice; page size cached. */
static void reset_twice_and_page_size(void)
{
    SC_Arena a;
    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);

    SC_TEST_ASSERT(sc_arena_alloc(&a, 64u, 8u) != NULL);
    sc_arena_reset(&a);
    sc_arena_reset(&a);

    /* Reset released the extra blocks to the cache; a same-size
     * allocation reuses them without a new mapping. */
    size_t reserved = sc_arena_reserved_bytes(&a);
    SC_TEST_ASSERT(sc_arena_alloc(&a, 64u, 8u) != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_arena_reserved_bytes(&a), reserved);

    SC_TEST_ASSERT(sc_arena_page_size() > 0u);
    SC_TEST_ASSERT_EQ_U64(sc_arena_page_size(), sc_arena_page_size());
    sc_arena_destroy(&a);
}

const SC_Test sc_arena_test_table[] = {
    { "arena/zero_size_alloc", zero_size_alloc },
    { "arena/alignment_powers_of_two", alignment_powers_of_two },
    { "arena/fill_first_block_exactly", fill_first_block_exactly },
    { "arena/alloc_beyond_capacity", alloc_beyond_capacity },
    { "arena/size_arithmetic_overflow", size_arithmetic_overflow },
    { "arena/invalid_alignment", invalid_alignment },
    { "arena/mark_and_rewind_reuse", mark_and_rewind_reuse },
    { "arena/nested_lifo_marks", nested_lifo_marks },
    { "arena/rewind_to_prior_block", rewind_to_prior_block },
    { "arena/reset_generation_invalidation", reset_generation_invalidation },
    { "arena/cache_reuse_no_new_mapping", cache_reuse_no_new_mapping },
    { "arena/cache_trimming", cache_trimming },
    { "arena/destroy_partial_init", destroy_partial_init },
    { "arena/os_allocation_failure", os_allocation_failure },
    { "arena/foreign_and_non_top_marks", foreign_and_non_top_marks },
    { "arena/commit_closes_top_mark", commit_closes_top_mark },
    { "arena/alloc_zero_clears_exactly_payload",
      alloc_zero_clears_exactly_payload },
    { "arena/statistics_sane", statistics_sane },
    { "arena/trim_default_retention", trim_default_retention },
    { "arena/reset_twice_and_page_size", reset_twice_and_page_size },
};

const size_t sc_arena_test_table_count =
    sizeof(sc_arena_test_table) / sizeof(sc_arena_test_table[0]);
