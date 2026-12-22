/*
 * Buffer tests (scstd/buffer.h; design sections 4.4.1 and 4.7).
 *
 * The buffer is a segmented arena-owned chain. These tests verify the
 * chunk-chain behavior the compiler depends on: appends that cross a
 * chunk boundary, byte-level content across the whole chain, reset
 * that preserves and reuses the chain (proven through arena
 * reserved-bytes staying constant), zero-hint defaults, argument
 * validation, and the documented first-chunk-only sc_buffer_bytes
 * view versus buffer->length tracking the multi-chunk total.
 *
 * The real arena (scstd/arena.h) is used so the reset-reuse claim is
 * checked against genuine arena statistics, not a stub.
 *
 * No stdio, no heap, no <string.h> (scstd/string.h shadows it under
 * -Iscstd); local helpers do the byte walking.
 */

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "scstd/memory.h"
#include "test_harness.h"
#include "tests/test_print.h"

#include <stddef.h>

/* ---- local byte helpers (no <string.h> in repo code) ---------------- */

static size_t buf_test_strlen(const char *s)
{
    size_t length = 0u;

    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static bool buf_test_bytes_equal(const unsigned char *a, const unsigned char *b,
                                 size_t size)
{
    return sc_memcmp(a, b, size) == 0;
}

/* Counts chunks in the chain starting at first. */
static size_t buf_test_chunk_count(const SC_Buffer *buffer)
{
    SC_BufferChunk *chunk = buffer->first;
    size_t count = 0u;

    while (chunk != NULL) {
        ++count;
        chunk = chunk->next;
    }
    return count;
}

/* Total used bytes across the chain; must equal buffer->length. */
static size_t buf_test_chain_used(const SC_Buffer *buffer)
{
    SC_BufferChunk *chunk = buffer->first;
    size_t total = 0u;

    while (chunk != NULL) {
        total += chunk->used;
        chunk = chunk->next;
    }
    return total;
}

/* Copies the whole chain into dst; returns bytes copied. */
static size_t buf_test_chain_copy(const SC_Buffer *buffer,
                                  unsigned char *dst, size_t capacity)
{
    SC_BufferChunk *chunk = buffer->first;
    size_t total = 0u;

    while (chunk != NULL) {
        for (size_t i = 0u; i < chunk->used; ++i) {
            if (total < capacity) {
                dst[total] = chunk->data[i];
            }
            ++total;
        }
        chunk = chunk->next;
    }
    return total;
}

/* ---- tests ----------------------------------------------------------- */

static void buffer_init_and_append_single_chunk(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    static const char text[] = "single chunk payload";
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_init(&buffer, &arena, 256u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_append(&buffer, text, buf_test_strlen(text));
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(buffer.length, buf_test_strlen(text));
    SC_TEST_ASSERT_EQ_U64(buf_test_chunk_count(&buffer), 1u);
    SC_TEST_ASSERT(buffer.first != NULL && buffer.first->next == NULL);
    SC_TEST_ASSERT(buffer.current == buffer.first);

    SC_Bytes view = sc_buffer_bytes(&buffer);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT_EQ_U64(view.length, buf_test_strlen(text));
    SC_TEST_ASSERT(buf_test_bytes_equal(view.data,
                                        (const unsigned char *)text,
                                        view.length));
    sc_arena_destroy(&arena);
}

static void buffer_append_across_chunk_boundary(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    /* 2x hint bytes: hint 32, payload 64 -> at least 2 chunks. */
    const size_t hint = 32u;
    const size_t payload = 64u;
    static unsigned char expected[64];
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    for (size_t i = 0u; i < payload; ++i) {
        expected[i] = (unsigned char)(i * 7u + 3u);
    }

    status = sc_buffer_init(&buffer, &arena, hint);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_append(&buffer, expected, payload);
    SC_TEST_ASSERT(status == SC_OK);

    SC_TEST_ASSERT(buffer.length == payload);
    SC_TEST_ASSERT(buf_test_chain_used(&buffer) == buffer.length);
    SC_TEST_ASSERT(buf_test_chunk_count(&buffer) >= 2u);

    /* Byte-exact content verified by walking the chunk chain. */
    static unsigned char actual[64];
    size_t copied = buf_test_chain_copy(&buffer, actual, sizeof actual);
    SC_TEST_ASSERT_EQ_U64(copied, payload);
    SC_TEST_ASSERT(buf_test_bytes_equal(actual, expected, payload));
    sc_arena_destroy(&arena);
}

static void buffer_append_byte_and_mixed(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    const size_t hint = 8u; /* tiny hint forces multiple chunks */
    static unsigned char expected[24];
    static unsigned char actual[24];
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_init(&buffer, &arena, hint);
    SC_TEST_ASSERT(status == SC_OK);

    for (size_t i = 0u; i < 24u; ++i) {
        expected[i] = (unsigned char)(0xA0u + i);
    }

    /* Bulk then single bytes then bulk: mixed append pattern. */
    status = sc_buffer_append(&buffer, expected, 10u);
    SC_TEST_ASSERT(status == SC_OK);
    for (size_t i = 10u; i < 18u; ++i) {
        status = sc_buffer_append_byte(&buffer, expected[i]);
        SC_TEST_ASSERT(status == SC_OK);
    }
    status = sc_buffer_append(&buffer, expected + 18u, 6u);
    SC_TEST_ASSERT(status == SC_OK);

    SC_TEST_ASSERT_EQ_U64(buffer.length, 24u);
    SC_TEST_ASSERT(buf_test_chunk_count(&buffer) >= 2u);

    size_t copied = buf_test_chain_copy(&buffer, actual, sizeof actual);
    SC_TEST_ASSERT_EQ_U64(copied, 24u);
    SC_TEST_ASSERT(buf_test_bytes_equal(actual, expected, 24u));
    sc_arena_destroy(&arena);
}

static void buffer_reset_preserves_chain_and_reuses(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    const size_t hint = 16u;
    static unsigned char payload[48];
    static unsigned char first[48];
    static unsigned char second[48];
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    for (size_t i = 0u; i < 48u; ++i) {
        payload[i] = (unsigned char)(i + 1u);
    }

    status = sc_buffer_init(&buffer, &arena, hint);
    SC_TEST_ASSERT(status == SC_OK);

    size_t reserved_before_fill = sc_arena_reserved_bytes(&arena);
    status = sc_buffer_append(&buffer, payload, 48u);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(buffer.length, 48u);
    size_t chunks_before = buf_test_chunk_count(&buffer);

    /* Identical bytes after reset: re-append the same payload. */
    size_t copied = buf_test_chain_copy(&buffer, first, sizeof first);
    SC_TEST_ASSERT_EQ_U64(copied, 48u);

    size_t reserved_after_fill = sc_arena_reserved_bytes(&arena);
    SC_TEST_ASSERT(reserved_after_fill >= reserved_before_fill);

    sc_buffer_reset(&buffer);
    SC_TEST_ASSERT_EQ_U64(buffer.length, 0u);
    /* Every chunk in the retained chain reports zero used bytes. */
    SC_TEST_ASSERT_EQ_U64(buf_test_chain_used(&buffer), 0u);
    SC_TEST_ASSERT_EQ_U64(buf_test_chunk_count(&buffer), chunks_before);

    /*
     * The reuse claim: after reset, appending the same amount must
     * NOT grow arena reserved_bytes (the chain is retained, chunks
     * are re-filled, no new arena allocation happens).
     */
    status = sc_buffer_append(&buffer, payload, 48u);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(buffer.length, 48u);
    size_t reserved_after_reuse = sc_arena_reserved_bytes(&arena);
    SC_TEST_ASSERT_EQ_U64(reserved_after_reuse, reserved_after_fill);
    SC_TEST_ASSERT_EQ_U64(buf_test_chunk_count(&buffer), chunks_before);

    copied = buf_test_chain_copy(&buffer, second, sizeof second);
    SC_TEST_ASSERT_EQ_U64(copied, 48u);
    SC_TEST_ASSERT(buf_test_bytes_equal(second, first, 48u));
    sc_arena_destroy(&arena);
}

static void buffer_zero_size_append(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_init(&buffer, &arena, 64u);
    SC_TEST_ASSERT(status == SC_OK);

    status = sc_buffer_append(&buffer, NULL, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(buffer.length, 0u);
    SC_TEST_ASSERT(buffer.first == NULL);

    /* Zero-size append after content is also OK and changes nothing. */
    status = sc_buffer_append(&buffer, "x", 1u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_append(&buffer, NULL, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(buffer.length, 1u);
    sc_arena_destroy(&arena);
}

static void buffer_zero_hint_init_uses_page_default(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    size_t page = sc_arena_page_size();
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(page > 0u);

    status = sc_buffer_init(&buffer, &arena, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    /* The hint is the page size, not zero: first chunk is a page. */
    SC_TEST_ASSERT_EQ_U64(buffer.next_chunk_hint, page);

    status = sc_buffer_append(&buffer, "a", 1u);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(buffer.first != NULL);
    SC_TEST_ASSERT_EQ_U64(buffer.first->capacity, page);
    sc_arena_destroy(&arena);
}

static void buffer_invalid_arguments(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);

    status = sc_buffer_init(NULL, &arena, 64u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_buffer_init(&buffer, NULL, 64u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    status = sc_buffer_init(&buffer, &arena, 64u);
    SC_TEST_ASSERT(status == SC_OK);

    status = sc_buffer_append(NULL, "x", 1u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_buffer_append(&buffer, "x", 1u);
    SC_TEST_ASSERT(status == SC_OK);
    /* Non-zero size with NULL data is rejected. */
    status = sc_buffer_append(&buffer, NULL, 4u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    /* Append with NULL buffer. */
    status = sc_buffer_append_byte(NULL, 1u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    /* reset(NULL) must not crash. */
    sc_buffer_reset(NULL);
    /* bytes(NULL) yields the empty view. */
    SC_Bytes view = sc_buffer_bytes(NULL);
    SC_TEST_ASSERT(view.data == NULL && view.length == 0u);
    sc_arena_destroy(&arena);
}

static void buffer_reset_then_append_identical_bytes(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    const size_t hint = 16u;
    static unsigned char payload[40];
    static unsigned char pass_a[40];
    static unsigned char pass_b[40];
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    for (size_t i = 0u; i < 40u; ++i) {
        payload[i] = (unsigned char)(0x40u + i);
    }

    status = sc_buffer_init(&buffer, &arena, hint);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_append(&buffer, payload, 40u);
    SC_TEST_ASSERT(status == SC_OK);
    size_t copied = buf_test_chain_copy(&buffer, pass_a, sizeof pass_a);
    SC_TEST_ASSERT_EQ_U64(copied, 40u);

    /* Reset is a cursor operation: chunks keep their capacity. */
    sc_buffer_reset(&buffer);
    SC_TEST_ASSERT(buffer.current == buffer.first);

    status = sc_buffer_append(&buffer, payload, 40u);
    SC_TEST_ASSERT(status == SC_OK);
    copied = buf_test_chain_copy(&buffer, pass_b, sizeof pass_b);
    SC_TEST_ASSERT_EQ_U64(copied, 40u);
    SC_TEST_ASSERT(buf_test_bytes_equal(pass_a, pass_b, 40u));
    SC_TEST_ASSERT(buf_test_bytes_equal(pass_b, payload, 40u));
    sc_arena_destroy(&arena);
}

static void buffer_length_tracks_multichunk_total(void)
{
    SC_Arena arena;
    SC_Buffer buffer;
    const size_t hint = 16u;
    const size_t payload = 48u; /* 3 chunks at this hint */
    static unsigned char expected[48];
    SC_Status status = sc_arena_init(&arena, 0u, 0u);

    SC_TEST_ASSERT(status == SC_OK);
    for (size_t i = 0u; i < payload; ++i) {
        expected[i] = (unsigned char)(i ^ 0x5Au);
    }

    status = sc_buffer_init(&buffer, &arena, hint);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_buffer_append(&buffer, expected, payload);
    SC_TEST_ASSERT(status == SC_OK);

    /*
     * Documented limitation, asserted exactly: buffer->length tracks
     * the true multi-chunk total, while sc_buffer_bytes covers only
     * the FIRST chunk. Both facts are checked here.
     */
    SC_TEST_ASSERT_EQ_U64(buffer.length, payload);
    SC_TEST_ASSERT(buf_test_chunk_count(&buffer) >= 3u);
    SC_TEST_ASSERT_EQ_U64(buf_test_chain_used(&buffer), payload);

    SC_Bytes view = sc_buffer_bytes(&buffer);
    SC_TEST_ASSERT(view.data == buffer.first->data);
    SC_TEST_ASSERT_EQ_U64(view.length, buffer.first->used);
    SC_TEST_ASSERT(view.length < buffer.length); /* view is partial */
    SC_TEST_ASSERT_EQ_U64(view.length, 16u);     /* exactly one hint chunk */
    sc_arena_destroy(&arena);
}

/* ---- table ------------------------------------------------------------ */

const SC_Test sc_buffer_test_table[] = {
    {"buffer/init_single_chunk", buffer_init_and_append_single_chunk},
    {"buffer/append_across_chunk_boundary", buffer_append_across_chunk_boundary},
    {"buffer/append_byte_and_mixed", buffer_append_byte_and_mixed},
    {"buffer/reset_preserves_chain_and_reuses", buffer_reset_preserves_chain_and_reuses},
    {"buffer/zero_size_append", buffer_zero_size_append},
    {"buffer/zero_hint_uses_page_default", buffer_zero_hint_init_uses_page_default},
    {"buffer/invalid_arguments", buffer_invalid_arguments},
    {"buffer/reset_then_append_identical", buffer_reset_then_append_identical_bytes},
    {"buffer/length_vs_first_chunk_view", buffer_length_tracks_multichunk_total},
};

const size_t sc_buffer_test_table_count =
    sizeof sc_buffer_test_table / sizeof sc_buffer_test_table[0];
