#ifndef SCSTD_ARENA_H
#define SCSTD_ARENA_H

#include "base.h"

typedef struct SC_ArenaBlock SC_ArenaBlock;

typedef struct {
    SC_ArenaBlock *first;
    SC_ArenaBlock *current;
    SC_ArenaBlock *cache;
    size_t next_block_hint;
    size_t retention_hint;
    size_t used_bytes;
    size_t reserved_bytes;
    size_t peak_used_bytes;
    uint64_t arena_cookie;
    uint64_t next_mark_serial;
    uint64_t active_mark_serial;
    uint32_t generation;
    SC_Status last_status;
} SC_Arena;

typedef struct {
    SC_ArenaBlock *block;
    size_t offset;
    uint64_t arena_cookie;
    uint64_t serial;
    uint64_t parent_serial;
    uint32_t generation;
} SC_ArenaMark;

SC_Status sc_arena_init(
    SC_Arena *arena,
    size_t initial_block_hint,
    size_t retention_hint
);

void *sc_arena_alloc(
    SC_Arena *arena,
    size_t size,
    size_t alignment
);

void *sc_arena_alloc_zero(
    SC_Arena *arena,
    size_t size,
    size_t alignment
);

SC_ArenaMark sc_arena_mark(SC_Arena *arena);
SC_Status sc_arena_rewind(SC_Arena *arena, SC_ArenaMark mark);
SC_Status sc_arena_commit(SC_Arena *arena, SC_ArenaMark mark);
void sc_arena_reset(SC_Arena *arena);
size_t sc_arena_trim(SC_Arena *arena);
void sc_arena_destroy(SC_Arena *arena);

/* Statistics: distinct quantities per design section 4.4. */
size_t sc_arena_requested_live_bytes(const SC_Arena *arena);
size_t sc_arena_occupied_bytes(const SC_Arena *arena);
size_t sc_arena_reserved_bytes(const SC_Arena *arena);
size_t sc_arena_peak_used_bytes(const SC_Arena *arena);
size_t sc_arena_trimmed_bytes(const SC_Arena *arena);
size_t sc_arena_page_size(void);

#endif
