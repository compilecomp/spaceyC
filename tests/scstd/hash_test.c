/*
 * tests/scstd/hash_test.c — SC_Map tests (design 3.5 / 4.8).
 *
 * Exports sc_hash_test_table / sc_hash_test_table_count for the
 * registry. No stdio, no malloc, no VLA, no recursion.
 *
 * The map needs three SC_Arena instances. The real arena.c belongs to
 * another agent; this file includes "arena.h" only for the types and
 * calls sc_arena_init/reset/alloc_zero through the real (or stub)
 * implementation at link time.
 *
 * Insert-failure paths (growth allocation failing) are NOT testable
 * without an allocation-failure injection stub: skipped, noted.
 */

#include "test_harness.h"
#include "tests/test_print.h"

#include "arena.h"
#include "hash.h"

#include <stddef.h>

/* Static arenas (page-scale, no heap). Initialized once per test by a
 * helper since tests may run in any order. */
static SC_Arena sc_hash_arena_a;
static SC_Arena sc_hash_arena_b;
static SC_Arena sc_hash_arena_e;
static int sc_hash_arenas_ready = 0;

static SC_Map sc_hash_map;

static void sc_hash_setup(void)
{
    if (sc_hash_arenas_ready == 0) {
        sc_arena_init(&sc_hash_arena_a, 1u << 20u, 0u);
        sc_arena_init(&sc_hash_arena_b, 1u << 20u, 0u);
        sc_arena_init(&sc_hash_arena_e, 1u << 20u, 0u);
        sc_hash_arenas_ready = 1;
    } else {
        sc_arena_reset(&sc_hash_arena_a);
        sc_arena_reset(&sc_hash_arena_b);
        sc_arena_reset(&sc_hash_arena_e);
    }
}

static void sc_test_map_init_and_basic(void)
{
    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 0u);
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 42u) == SIZE_MAX);

    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 42u, 7u) == SC_OK);
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 1u);
    {
        size_t index = sc_map_find(&sc_hash_map, 42u);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].key == 42u);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == 7u);
    }

    /* find on NULL map: SIZE_MAX. */
    SC_TEST_ASSERT(sc_map_find(NULL, 42u) == SIZE_MAX);
    /* count on NULL map: 0. */
    SC_TEST_ASSERT(sc_map_count(NULL) == 0u);
    /* remove absent key: error. */
    SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 999u) == SC_ERROR);
}

static void sc_test_map_init_invalid_args(void)
{
    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(NULL, &sc_hash_arena_a, &sc_hash_arena_b,
                               &sc_hash_arena_e, 16u, 16u) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, NULL, &sc_hash_arena_b,
                               &sc_hash_arena_e, 16u, 16u) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a, NULL,
                               &sc_hash_arena_e, 16u, 16u) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, NULL, 16u, 16u) ==
                   SC_INVALID_ARGUMENT);
    /* insert on NULL map: invalid argument. */
    SC_TEST_ASSERT(sc_map_insert(NULL, 1u, 1u) == SC_INVALID_ARGUMENT);
}

static void sc_test_map_update_in_place(void)
{
    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 10u, 100u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 10u, 200u) == SC_OK);
    /* Update does not create a new entry nor change count. */
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 1u);
    {
        size_t index = sc_map_find(&sc_hash_map, 10u);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == 200u);
    }
}

static void sc_test_map_remove_and_tombstone_reinsert(void)
{
    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 5u, 55u) == SC_OK);
    SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 5u) == SC_OK);

    /* Removed → find reports absent. */
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 5u) == SIZE_MAX);
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 0u);
    /* Double remove: absent now. */
    SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 5u) == SC_ERROR);

    /* Reinsert after remove walks the tombstone path. */
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 5u, 66u) == SC_OK);
    {
        size_t index = sc_map_find(&sc_hash_map, 5u);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == 66u);
    }
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 1u);
}

static void sc_test_map_remove_leaves_entries_stable(void)
{
    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 1u, 11u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 2u, 22u) == SC_OK);
    {
        size_t first_index = sc_map_find(&sc_hash_map, 1u);
        size_t second_index = sc_map_find(&sc_hash_map, 2u);
        SC_TEST_ASSERT(first_index != second_index);

        SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 1u) == SC_OK);

        /* Entry records stay in the array: earlier indices stay valid. */
        SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 2u) == second_index);
        SC_TEST_ASSERT(sc_hash_map.entries[first_index].key == 1u);
        SC_TEST_ASSERT((sc_hash_map.entries[first_index].flags &
                        SC_MAP_FLAG_TOMBSTONE) != 0u);
    }
}

static void sc_test_map_tombstone_probing_correctness(void)
{
    /* insert 100 keys, remove 50, find remaining 50: exercises find()
     * scanning past tombstones to the end of each probe run. */
    uint32_t k;

    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    for (k = 1u; k <= 100u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k * 10u) == SC_OK);
    }
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 100u);

    for (k = 1u; k <= 50u; ++k) {
        SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, k) == SC_OK);
    }
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 50u);

    for (k = 1u; k <= 50u; ++k) {
        SC_TEST_ASSERT(sc_map_find(&sc_hash_map, k) == SIZE_MAX);
    }
    for (k = 51u; k <= 100u; ++k) {
        size_t index = sc_map_find(&sc_hash_map, k);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == k * 10u);
    }

    /* Reinsert removed keys into tombstone slots; all still findable. */
    for (k = 1u; k <= 50u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k * 20u) == SC_OK);
    }
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 100u);
    for (k = 1u; k <= 100u; ++k) {
        size_t index = sc_map_find(&sc_hash_map, k);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == k *
                   (k <= 50u ? 20u : 10u));
    }
}

/*
 * sc_map_get (wave 4 addition): the VALUE lookup callers must use.
 * After remove+reinsert the entry index and the value decouple
 * (insert's tombstone-reuse path rewrites an old entry in place), so
 * a caller that stored the ENTRY index as a stable meaning reads the
 * wrong record — the wave 4 fuzz finding behind the macro table fix.
 * This test pins both the decoupling and sc_map_get's contract.
 */
static void sc_test_map_get_value_after_reinsert(void)
{
    uint32_t value = 0u;

    sc_hash_setup();
    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 7u, 100u) == SC_OK);
    SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 7u) == SC_OK);
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 7u, 200u) == SC_OK);
    /* sc_map_get returns the CURRENT value, not a stale one. */
    SC_TEST_ASSERT(sc_map_get(&sc_hash_map, 7u, &value));
    SC_TEST_ASSERT_EQ_U64((uint64_t)value, 200u);
    /* The entry index the map reused is not a stable meaning: it may
     * point at the rewritten old entry. The VALUE is authoritative. */
    SC_TEST_ASSERT(sc_hash_map.entries[sc_map_find(&sc_hash_map, 7u)]
                       .value == 200u);
    /* Absent keys and NULL safety. */
    SC_TEST_ASSERT(!sc_map_get(&sc_hash_map, 8u, &value));
    SC_TEST_ASSERT(!sc_map_get(NULL, 7u, &value));
}

static void sc_test_map_growth_stress(void)
{
    /* 1000 keys: bucket growth must trigger multiple times (16 → 2048),
     * every key findable, count exact. */
    uint32_t k;
    size_t growths_seen = 0u;
    size_t last_bucket_count = 16u;

    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    for (k = 1u; k <= 1000u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k * 3u) == SC_OK);
        if (sc_hash_map.bucket_count != last_bucket_count) {
            ++growths_seen;
            last_bucket_count = sc_hash_map.bucket_count;
        }
    }

    SC_TEST_ASSERT(growths_seen >= 4u); /* 16→32→64→...→2048 at 3/4 load */
    sc_test_print_line("hash growths seen", (uint64_t)growths_seen);
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 1000u);

    for (k = 1u; k <= 1000u; ++k) {
        size_t index = sc_map_find(&sc_hash_map, k);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == k * 3u);
    }
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 1001u) == SIZE_MAX);
}

static void sc_test_map_colliding_probe_chain(void)
{
    /* Force probe chains: keys hashing adjacently are hard to choose by
     * hand, so rely on 200 sequential keys in a small table: collisions
     * and growth must keep every key findable. */
    uint32_t k;

    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 4u) == SC_OK);
    for (k = 100u; k < 300u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k + 1u) == SC_OK);
    }
    for (k = 100u; k < 300u; ++k) {
        size_t index = sc_map_find(&sc_hash_map, k);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == k + 1u);
    }
    /* Remove middle key that sits in someone's probe path, verify
     * neighbors on both sides remain findable. */
    SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, 200u) == SC_OK);
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 200u) == SIZE_MAX);
    for (k = 199u; k <= 201u; k += 2u) {
        SC_TEST_ASSERT(sc_map_find(&sc_hash_map, k) != SIZE_MAX);
    }
}

static void sc_test_map_update_after_growth(void)
{
    /* Entries copied by entry-array growth must still be findable and
     * updatable (stale-copy bugs show up here). */
    uint32_t k;

    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    for (k = 1u; k <= 40u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k) == SC_OK);
    }
    for (k = 1u; k <= 40u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k + 1000u) == SC_OK);
    }
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 40u);
    for (k = 1u; k <= 40u; ++k) {
        size_t index = sc_map_find(&sc_hash_map, k);
        SC_TEST_ASSERT(index != SIZE_MAX);
        SC_TEST_ASSERT(sc_hash_map.entries[index].value == k + 1000u);
    }
}

/* Regression: after growth the fresh-entry path must PROBE for a free
 * slot on the new table. Writing the initial slot clobbered an
 * existing binding when the re-inserted key hashed to the same slot
 * (keys 1..11, remove 1..3, insert 100: growth 16->32, slot(100)
 * collided with key 4's slot and silently dropped key 4). */
static void sc_test_map_insert_after_growth_probes(void)
{
    uint32_t k;

    sc_hash_setup();

    SC_TEST_ASSERT(sc_map_init(&sc_hash_map, &sc_hash_arena_a,
                               &sc_hash_arena_b, &sc_hash_arena_e,
                               16u, 16u) == SC_OK);
    for (k = 1u; k <= 11u; ++k) {
        SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, k, k * 10u) == SC_OK);
    }
    for (k = 1u; k <= 3u; ++k) {
        SC_TEST_ASSERT(sc_map_remove(&sc_hash_map, k) == SC_OK);
    }
    SC_TEST_ASSERT(sc_map_insert(&sc_hash_map, 100u, 1u) == SC_OK);

    /* Every surviving key must still be found after the growth. */
    for (k = 4u; k <= 11u; ++k) {
        SC_TEST_ASSERT(sc_map_find(&sc_hash_map, k) != SIZE_MAX);
    }
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 100u) != SIZE_MAX);
    SC_TEST_ASSERT(sc_map_find(&sc_hash_map, 1u) == SIZE_MAX);

    /* Occupancy counts only OCCUPIED entries: 11 inserted - 3 removed
     * + 1 new = 9. Tombstoned array slots must not be counted. */
    SC_TEST_ASSERT(sc_map_count(&sc_hash_map) == 9u);
}

/* --- table ------------------------------------------------------------ */

const SC_Test sc_hash_test_table[] = {
    {"map_init_and_basic", sc_test_map_init_and_basic},
    {"map_init_invalid_args", sc_test_map_init_invalid_args},
    {"map_update_in_place", sc_test_map_update_in_place},
    {"map_remove_and_tombstone_reinsert",
     sc_test_map_remove_and_tombstone_reinsert},
    {"map_remove_leaves_entries_stable",
     sc_test_map_remove_leaves_entries_stable},
    {"map_tombstone_probing_correctness",
     sc_test_map_tombstone_probing_correctness},
    {"map_get_value_after_reinsert", sc_test_map_get_value_after_reinsert},
    {"map_growth_stress", sc_test_map_growth_stress},
    {"map_colliding_probe_chain", sc_test_map_colliding_probe_chain},
    {"map_update_after_growth", sc_test_map_update_after_growth},
    {"map_insert_after_growth_probes", sc_test_map_insert_after_growth_probes},
};

const size_t sc_hash_test_table_count =
    sizeof(sc_hash_test_table) / sizeof(sc_hash_test_table[0]);
