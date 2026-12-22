#ifndef SCSTD_BUFFER_H
#define SCSTD_BUFFER_H

#include "base.h"
#include "arena.h"

typedef struct SC_BufferChunk SC_BufferChunk;

struct SC_BufferChunk {
    struct SC_BufferChunk *next;
    size_t capacity;
    size_t used;
    unsigned char data[];
};

typedef struct {
    SC_BufferChunk *first;
    SC_BufferChunk *current;
    SC_BufferChunk *last;
    size_t length;
    size_t retained_capacity;
    size_t next_chunk_hint;
    SC_Arena *owner;
} SC_Buffer;

SC_Status sc_buffer_init(SC_Buffer *buffer, SC_Arena *owner, size_t initial_chunk_hint);
SC_Status sc_buffer_append(SC_Buffer *buffer, const void *data, size_t size);
SC_Status sc_buffer_append_byte(SC_Buffer *buffer, uint8_t byte);
void sc_buffer_reset(SC_Buffer *buffer);
SC_Bytes sc_buffer_bytes(const SC_Buffer *buffer);

#endif
