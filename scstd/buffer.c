#include "buffer.h"
#include "memory.h"

#include <stdckdint.h>
#include <stddef.h>

/*
 * Segmented arena-owned buffer (design sections 4.4.1 and 4.7).
 *
 * Chunks live in the owning arena as single allocations: the chunk
 * header plus the payload in the same block, payload reachable
 * through the flexible array member. Appending fills the current
 * chunk first, then advances into an already retained next chunk
 * before allocating anything new, so a reset buffer reuses its whole
 * chain without touching the arena. The chain is only released when
 * the owning arena is reset or destroyed; the buffer cannot return
 * individual chunks to a shared arena (design 4.4.1).
 */

/* Zero hint default: one arena page, with a conservative fallback. */
#define SC_BUFFER_DEFAULT_CHUNK 4096u

/* Chunk header plus payload is one allocation; check the sum. */
static SC_BufferChunk *sc_buffer_chunk_new(SC_Arena *owner, size_t capacity)
{
    size_t total;

    if (capacity == 0u) {
        return NULL;
    }

    if (ckd_add(&total, offsetof(SC_BufferChunk, data), capacity)) {
        return NULL;
    }

    SC_BufferChunk *chunk =
        (SC_BufferChunk *)sc_arena_alloc(owner, total, _Alignof(SC_BufferChunk));
    if (chunk == NULL) {
        return NULL;
    }

    /* Initialize only the fields that are read (ACS 44.1/44.2): the
     * payload itself is written by append before any read. */
    chunk->next = NULL;
    chunk->capacity = capacity;
    chunk->used = 0u;
    return chunk;
}

SC_Status sc_buffer_init(SC_Buffer *buffer, SC_Arena *owner, size_t initial_chunk_hint)
{
    if (buffer == NULL || owner == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    size_t hint = initial_chunk_hint;
    if (hint == 0u) {
        hint = sc_arena_page_size();
        if (hint == 0u) {
            hint = SC_BUFFER_DEFAULT_CHUNK;
        }
    }

    buffer->first = NULL;
    buffer->current = NULL;
    buffer->last = NULL;
    buffer->length = 0u;
    buffer->retained_capacity = 0u;
    buffer->next_chunk_hint = hint;
    buffer->owner = owner;
    return SC_OK;
}

SC_Status sc_buffer_append(SC_Buffer *buffer, const void *data, size_t size)
{
    if (buffer == NULL || buffer->owner == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    if (size == 0u) {
        return SC_OK;
    }

    if (data == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    const unsigned char *src = (const unsigned char *)data;
    size_t remaining = size;

    while (remaining > 0u) {
        if (buffer->current == NULL) {
            /* Fresh (or never-filled) buffer: create the first chunk. */
            SC_BufferChunk *chunk =
                sc_buffer_chunk_new(buffer->owner, buffer->next_chunk_hint);
            if (chunk == NULL) {
                return SC_OUT_OF_MEMORY;
            }

            if (buffer->last != NULL) {
                buffer->last->next = chunk;
            } else {
                buffer->first = chunk;
            }

            buffer->last = chunk;
            buffer->current = chunk;
            buffer->retained_capacity += chunk->capacity;
            /* Fill the just-created first chunk on the next pass; do
             * not fall through, which would allocate a second chunk
             * and leave the first one permanently empty. */
            continue;
        } else {
            size_t room = buffer->current->capacity - buffer->current->used;
            if (room > 0u) {
                size_t take = room < remaining ? room : remaining;
                /* Chunk tail and the caller's source never overlap:
                 * the payload was just allocated for this buffer. */
                (void)sc_memcpy(buffer->current->data + buffer->current->used, src, take);
                buffer->current->used += take;
                buffer->length += take;
                src += take;
                remaining -= take;
            }

            if (remaining == 0u) {
                break;
            }

            /* Current chunk is full. An existing retained next chunk is
             * reused before any new allocation (design 4.4.1). */
            if (buffer->current->next != NULL) {
                buffer->current = buffer->current->next;
                continue;
            }
        }

        /* No retained chunk available: allocate the next one and grow
         * the hint geometrically. Only the doubling is checked; there
         * is no arbitrary hard capacity cap. */
        size_t capacity = buffer->next_chunk_hint;
        SC_BufferChunk *chunk = sc_buffer_chunk_new(buffer->owner, capacity);
        if (chunk == NULL) {
            return SC_OUT_OF_MEMORY;
        }

        buffer->last->next = chunk;
        buffer->last = chunk;
        buffer->current = chunk;
        buffer->retained_capacity += capacity;

        size_t doubled;
        if (!ckd_mul(&doubled, capacity, 2u)) {
            buffer->next_chunk_hint = doubled;
        }
        /* On doubling overflow the hint stays at this capacity; the
         * next chunk simply keeps the same size. */
    }

    return SC_OK;
}

SC_Status sc_buffer_append_byte(SC_Buffer *buffer, uint8_t byte)
{
    return sc_buffer_append(buffer, &byte, 1u);
}

void sc_buffer_reset(SC_Buffer *buffer)
{
    if (buffer == NULL) {
        return;
    }

    /* Walk the whole chain resetting cursors; the chain itself, the
     * retained capacity, the growth hint and the owner are preserved
     * (design 4.4.1: current returns to first, first is never orphaned
     * while its chunks stay allocated). */
    SC_BufferChunk *chunk = buffer->first;
    while (chunk != NULL) {
        chunk->used = 0u;
        chunk = chunk->next;
    }

    buffer->current = buffer->first;
    buffer->length = 0u;
}

SC_Bytes sc_buffer_bytes(const SC_Buffer *buffer)
{
    if (buffer == NULL || buffer->first == NULL) {
        SC_Bytes empty = {NULL, 0u};
        return empty;
    }

    /*
     * Limitation (documented by contract): the view covers only the
     * FIRST chunk. Multi-chunk content must be consumed chunk-wise by
     * walking buffer->first ->next and reading data[0..used). The
     * wave-1 users of this accessor are bounded single-chunk
     * formatting buffers; length reflects only the first chunk here,
     * while buffer->length tracks the true total.
     */
    SC_Bytes view = {buffer->first->data, buffer->first->used};
    return view;
}
