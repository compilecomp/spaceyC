/*
 * scstd/hash.c — open-addressed uint32→uint32 map (design sections
 * 3.5 and 4.8; C-standard rules 17.2, 61.1).
 *
 * REPRESENTATION (documented per the wave-1 contract):
 *   - buckets are uint32_t arrays; bucket value 0 = empty slot,
 *     any other value v means "entry (v-1) is stored here".
 *   - entries are STABLE, append-only SC_MapEntry records in the
 *     caller-owned entry arena: find() never moves them and remove()
 *     never removes them; it only flips SC_MAP_FLAG_TOMBSTONE.
 *   - two bucket arenas alternate (active / staging) so historical
 *     bucket arrays never accumulate (design 4.8 rule 6).
 *
 * INDEX ARITHMETIC: bucket_count is kept a power of two (enforced by
 * sc_map_init and growth), so bucket index = hash & (count-1): the
 * mask guarantees index < bucket_count with no modulo, no overflow.
 * Probe is linear: slot, slot+1, ... wrapped by mask. Unsigned wrap
 * in the hash mixing is defined behavior.
 *
 * GROWTH (design 4.8, exact procedure):
 *   load factor 3/4 of bucket_count →
 *   1. reset the STAGING bucket arena (old staging content is dead);
 *   2. allocate the new bucket array (2x, checked mul) there;
 *   3. reinsert every non-tombstone entry index by walking the stable
 *      entries array (historical versions do not accumulate because
 *      only the new array and the still-active old one exist);
 *   4. on ANY failure: return the status, active table untouched
 *      (staging was reset first, so it is already clean);
 *   5. only after success: swap active/staging pointers AND the two
 *      arena pointers, then reset the OLD arena (which is now pointed
 *      to by staging_bucket_arena) so its memory is reusable.
 *
 * ENTRY GROWTH (decision, documented): entries use a doubling array
 * allocated fresh in the entry arena with a single copy of the old
 * entries; the old array stays in the arena until the OWNER rewinds
 * the arena at a safe boundary (scope/function end). Entries are
 * otherwise append-only and stable, so find() results (entry indices)
 * stay valid across bucket growth. Within one arena generation the
 * dead entry arrays are bounded (doubling ⇒ geometric series), and
 * the caller-managed arena lifetime is what reclaims them.
 *
 * Scope rollback via undo log / insertion watermark is NOT part of
 * wave 1 (skipped per plan; noted here per design 3.5/4.8).
 *
 * No stdio, no malloc, no VLA, no recursion; byte/word loops only.
 */

#include "arena.h" /* first: hash.h references SC_Arena without including this */
#include "hash.h"

#include "memory.h"

#include <stddef.h>

/* Load factor 3/4: grow when occupancy*4 >= bucket_count*3. Chosen to
 * keep linear-probe expected probe count near O(1); a performance
 * parameter, not a memory limit (design 4.8). */
#define SC_MAP_LOAD_NUM 4u
#define SC_MAP_LOAD_DEN 3u

static size_t sc_map_round_up_pow2(size_t value, size_t minimum)
{
    size_t rounded = minimum;

    while (rounded < value) {
        if (rounded > (SIZE_MAX >> 1u)) {
            return 0u; /* doubling would overflow */
        }
        rounded <<= 1u;
    }
    return rounded;
}

static uint32_t sc_map_bucket_index(uint64_t hash, size_t bucket_count)
{
    /* bucket_count is a power of two; mask keeps the index in range. */
    return (uint32_t)(hash & (uint64_t)(bucket_count - 1u));
}

static SC_Status sc_map_grow(SC_Map *map)
{
    size_t new_count;
    size_t new_bytes;
    uint32_t *new_buckets;
    SC_Arena *swap_arena;
    size_t i;
    size_t occupied_after = 0u;

    /* 1. Reset the staging region; its prior contents are dead. */
    sc_arena_reset(map->staging_bucket_arena);

    /* 2. New bucket count: double, checked. */
    if (map->bucket_count > (SIZE_MAX >> 1u)) {
        return SC_OUT_OF_MEMORY;
    }
    new_count = map->bucket_count << 1u;
    if (!sc_checked_mul(new_count, sizeof(uint32_t), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }

    /* 3. Allocate the replacement table in staging. */
    new_buckets = (uint32_t *)sc_arena_alloc_zero(
        map->staging_bucket_arena, new_bytes, _Alignof(uint32_t));
    if (new_buckets == NULL) {
        return SC_OUT_OF_MEMORY; /* active table fully intact */
    }

    /* Reinsert every occupied (non-tombstone) entry: entries are the
     * stable source of truth; tombstones are simply not carried over.
     * Occupancy after growth is the number of reinserted entries, NOT
     * entry_count (which still counts tombstoned array slots). */
    for (i = 0u; i < map->entry_count; ++i) {
        SC_MapEntry *entry = &map->entries[i];
        uint32_t slot;
        uint32_t step;

        if ((entry->flags & SC_MAP_FLAG_OCCUPIED) == 0u) {
            continue; /* tombstone or never used */
        }
        ++occupied_after;
        slot = sc_map_bucket_index(entry->hash, new_count);
        step = 0u;
        while (step < (uint32_t)new_count) {
            if (new_buckets[slot] == 0u) {
                new_buckets[slot] = (uint32_t)(i + 1u);
                break;
            }
            slot = (uint32_t)((slot + 1u) & (uint32_t)(new_count - 1u));
            ++step;
        }
        if (step == (uint32_t)new_count) {
            /* Unreachable: occupied <= 3/4 of the OLD count, and the
             * new count is double. Guard kept for robustness. */
            return SC_OUT_OF_MEMORY;
        }
    }

    /* 4. (failure paths returned above) 5. Success: swap the bucket
     * arrays AND the arena roles, then reset the OLD region (now
     * referenced through staging_bucket_arena) for later reuse. */
    swap_arena = map->active_bucket_arena;
    map->active_bucket_arena = map->staging_bucket_arena;
    map->staging_bucket_arena = swap_arena;

    map->active_buckets = new_buckets;
    map->staging_buckets = NULL;
    map->bucket_count = new_count;
    map->occupancy = occupied_after; /* excludes tombstoned slots */

    sc_arena_reset(map->staging_bucket_arena); /* OLD region is reusable */
    return SC_OK;
}

SC_Status sc_map_init(
    SC_Map *map,
    SC_Arena *active_bucket_arena,
    SC_Arena *staging_bucket_arena,
    SC_Arena *entry_arena,
    size_t initial_bucket_count,
    size_t initial_entry_capacity)
{
    size_t bucket_bytes;
    size_t entry_bytes;
    size_t bucket_count;
    size_t entry_capacity;
    uint32_t *buckets;
    SC_MapEntry *entries;

    if (map == NULL || active_bucket_arena == NULL ||
        staging_bucket_arena == NULL || entry_arena == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    /* Buckets: power of two (mask arithmetic), minimum 16. */
    bucket_count =
        sc_map_round_up_pow2(initial_bucket_count, (size_t)16u);
    if (bucket_count == 0u) {
        return SC_OUT_OF_MEMORY;
    }

    /* Entries: capacity hint only, minimum 16; power of two is NOT
     * required for the entry array (mask arithmetic never touches it). */
    entry_capacity = initial_entry_capacity;
    if (entry_capacity < (size_t)16u) {
        entry_capacity = (size_t)16u;
    }

    if (!sc_checked_mul(bucket_count, sizeof(uint32_t), &bucket_bytes) ||
        !sc_checked_mul(entry_capacity, sizeof(SC_MapEntry), &entry_bytes)) {
        return SC_OUT_OF_MEMORY;
    }

    /* Both tables start in their own regions; staging is reset so a
     * growth from a fresh map sees a clean staging arena. Alignment
     * arguments must be powers of two (arena contract), so the entry
     * array uses _Alignof(SC_MapEntry), not sizeof. */
    sc_arena_reset(active_bucket_arena);
    buckets = (uint32_t *)sc_arena_alloc_zero(
        active_bucket_arena, bucket_bytes, _Alignof(uint32_t));
    if (buckets == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    sc_arena_reset(staging_bucket_arena);

    sc_arena_reset(entry_arena);
    entries = (SC_MapEntry *)sc_arena_alloc_zero(
        entry_arena, entry_bytes, _Alignof(SC_MapEntry));
    if (entries == NULL) {
        return SC_OUT_OF_MEMORY;
    }

    map->active_buckets = buckets;
    map->staging_buckets = NULL;
    map->bucket_count = bucket_count;
    map->occupancy = 0u;
    map->active_bucket_arena = active_bucket_arena;
    map->staging_bucket_arena = staging_bucket_arena;
    map->entries = entries;
    map->entry_count = 0u;
    map->entry_capacity = entry_capacity;
    map->entry_arena = entry_arena;
    return SC_OK;
}

bool sc_map_get(const SC_Map *map, uint32_t key, uint32_t *value_out)
{
    size_t index = sc_map_find(map, key);

    if (index == SIZE_MAX) {
        return false;
    }
    if (value_out != NULL) {
        *value_out = map->entries[index].value;
    }
    return true;
}

size_t sc_map_find(const SC_Map *map, uint32_t key)
{
    uint64_t hash;
    uint32_t slot;
    uint32_t step;

    if (map == NULL) {
        return SIZE_MAX;
    }
    hash = (uint64_t)key * 0x9e3779b97f4a7c15ull; /* integer mix, wraps */
    slot = sc_map_bucket_index(hash, map->bucket_count);

    /* Linear probe: continue PAST tombstones to the end of the run,
     * because an equal key may sit behind a tombstone. */
    for (step = 0u; step < (uint32_t)map->bucket_count; ++step) {
        uint32_t encoded = map->active_buckets[slot];
        if (encoded == 0u) {
            return SIZE_MAX; /* empty slot ends the run */
        }
        {
            const SC_MapEntry *entry = &map->entries[encoded - 1u];
            if ((entry->flags & SC_MAP_FLAG_OCCUPIED) != 0u &&
                entry->key == key) {
                return (size_t)(encoded - 1u);
            }
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(map->bucket_count - 1u));
    }
    return SIZE_MAX;
}

SC_Status sc_map_insert(SC_Map *map, uint32_t key, uint32_t value)
{
    uint64_t hash;
    uint32_t slot;
    uint32_t step;
    uint32_t first_tombstone;
    int have_tombstone;

    if (map == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    hash = (uint64_t)key * 0x9e3779b97f4a7c15ull;
    slot = sc_map_bucket_index(hash, map->bucket_count);
    first_tombstone = 0u;
    have_tombstone = 0;

    /* Update-in-place path and probe for a free slot in one scan. */
    for (step = 0u; step < (uint32_t)map->bucket_count; ++step) {
        uint32_t encoded = map->active_buckets[slot];
        if (encoded == 0u) {
            break; /* end of run: new key, no equal key exists */
        }
        {
            SC_MapEntry *entry = &map->entries[encoded - 1u];
            if ((entry->flags & SC_MAP_FLAG_OCCUPIED) != 0u) {
                if (entry->key == key) {
                    entry->value = value; /* existing key: update in place */
                    return SC_OK;
                }
            } else if (have_tombstone == 0) {
                first_tombstone = slot; /* reuse first tombstone for insert */
                have_tombstone = 1;
            }
        }
        slot = (uint32_t)((slot + 1u) & (uint32_t)(map->bucket_count - 1u));
    }

    /* New-key growth check: count occupied + 1 against load factor. */
    if (((map->entry_count + 1u) * (size_t)SC_MAP_LOAD_NUM >=
         map->bucket_count * (size_t)SC_MAP_LOAD_DEN) &&
        (map->entry_count + 1u < map->bucket_count)) {
        SC_Status growth = sc_map_grow(map);
        if (growth != SC_OK) {
            return growth; /* SC_OUT_OF_MEMORY; active table intact */
        }
        /* Re-probe on the new table (no tombstones exist right after
         * growth: growth swept them; but a key update cannot happen
         * here since the key was absent on the old table). The
         * INITIAL slot may still be occupied by a different key on
         * the doubled table: scan to the first free slot. */
        slot = sc_map_bucket_index(hash, map->bucket_count);
        have_tombstone = 0;
        for (step = 0u; step < (uint32_t)map->bucket_count; ++step) {
            if (map->active_buckets[slot] == 0u) {
                break;
            }
            slot = (uint32_t)((slot + 1u) &
                              (uint32_t)(map->bucket_count - 1u));
        }
        if (step == (uint32_t)map->bucket_count) {
            /* Unreachable (load factor keeps a free slot); guarded. */
            return SC_OUT_OF_MEMORY;
        }
    }

    if (have_tombstone != 0) {
        /* Reuse the remembered tombstone slot: find() still works
         * because we scan tombstones to the end of the run. */
        uint32_t encoded = map->active_buckets[first_tombstone];
        SC_MapEntry *entry = &map->entries[encoded - 1u];
        entry->key = key;
        entry->value = value;
        entry->hash = hash;
        entry->flags = SC_MAP_FLAG_OCCUPIED;
        ++map->occupancy; /* a tombstoned slot is occupied again */
        return SC_OK;
    }

    /* Fresh entry needed: entry array must have room. */
    if (map->entry_count >= map->entry_capacity) {
        size_t new_capacity;
        size_t entry_bytes;
        SC_MapEntry *new_entries;

        if (map->entry_capacity > (SIZE_MAX >> 1u)) {
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = map->entry_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_MapEntry), &entry_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_entries = (SC_MapEntry *)sc_arena_alloc_zero(
            map->entry_arena, entry_bytes, _Alignof(SC_MapEntry));
        if (new_entries == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(new_entries, map->entries,
                  map->entry_count * sizeof(SC_MapEntry));
        map->entries = new_entries;
        map->entry_capacity = new_capacity;
        /* Old array stays in the entry arena until the owner rewinds
         * the arena at a safe boundary (documented decision). */
    }

    /* Key space of uint32_t is far from exhausted here (entry index
     * is a size_t), but the contract reserves SC_LIMIT_EXCEEDED for
     * callers that key on exhausted identifier spaces. */
    {
        SC_MapEntry *entry = &map->entries[map->entry_count];
        entry->hash = hash;
        entry->key = key;
        entry->value = value;
        entry->flags = SC_MAP_FLAG_OCCUPIED;
        map->active_buckets[slot] = (uint32_t)(map->entry_count + 1u);
        ++map->entry_count;
        ++map->occupancy;
    }
    return SC_OK;
}

SC_Status sc_map_remove(SC_Map *map, uint32_t key)
{
    size_t index = sc_map_find(map, key);

    if (index == SIZE_MAX) {
        return SC_ERROR;
    }
    /* Entry STAYS in the entries array (append-only); only flags flip,
     * so live entry indices from earlier find() results stay valid. */
    map->entries[index].flags = SC_MAP_FLAG_TOMBSTONE;
    --map->occupancy;
    return SC_OK;
}

size_t sc_map_count(const SC_Map *map)
{
    if (map == NULL) {
        return 0u;
    }
    return map->occupancy; /* occupied = non-tombstone entries */
}
