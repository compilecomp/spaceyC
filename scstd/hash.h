#ifndef SCSTD_HASH_H
#define SCSTD_HASH_H

#include "base.h"

/*
 * Open-addressed uint32->uint32 map with stable entry storage and
 * replaceable bucket arrays (design sections 4.8 and 3.5).
 */
typedef struct {
    uint64_t hash;
    uint32_t key;
    uint32_t value;
    uint32_t flags;
} SC_MapEntry;

#define SC_MAP_FLAG_OCCUPIED   0x1u
#define SC_MAP_FLAG_TOMBSTONE  0x2u

typedef struct SC_Map SC_Map;
typedef struct SC_MapArenaOps SC_MapArenaOps;

/*
 * The map stores indices into a caller-owned stable entry array.
 * Buckets live in one of two caller-owned SC_Arena instances so
 * historical bucket arrays never accumulate (design section 4.8).
 */
struct SC_Map {
    uint32_t *active_buckets;
    uint32_t *staging_buckets;
    size_t bucket_count;
    size_t occupancy;
    SC_Arena *active_bucket_arena;
    SC_Arena *staging_bucket_arena;
    SC_MapEntry *entries;
    size_t entry_count;
    size_t entry_capacity;
    SC_Arena *entry_arena;
};

SC_Status sc_map_init(
    SC_Map *map,
    SC_Arena *active_bucket_arena,
    SC_Arena *staging_bucket_arena,
    SC_Arena *entry_arena,
    size_t initial_bucket_count,
    size_t initial_entry_capacity
);

/* Returns the entry index or SIZE_MAX when absent. */
size_t sc_map_find(const SC_Map *map, uint32_t key);

/*
 * Key lookup returning the stored VALUE. Returns false when the key
 * is absent (or the map is NULL); on true, *value_out holds the
 * value the key was last inserted with. This is the lookup callers
 * use when they care about the value: the entry index that
 * sc_map_find returns is a table-internal position that insert's
 * tombstone-reuse path may re-associate with a different key, so it
 * must never be stored as a stable meaning.
 */
bool sc_map_get(const SC_Map *map, uint32_t key, uint32_t *value_out);

/*
 * Inserts or updates. On insertion the entry is allocated in the
 * entry arena. Returns SC_LIMIT_EXCEEDED when the key space of
 * uint32_t keys is exhausted; growth failures return a status.
 */
SC_Status sc_map_insert(SC_Map *map, uint32_t key, uint32_t value);

SC_Status sc_map_remove(SC_Map *map, uint32_t key);
size_t sc_map_count(const SC_Map *map);

#endif
