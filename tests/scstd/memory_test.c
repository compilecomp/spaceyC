/*
 * tests/scstd/memory_test.c — memory primitives tests (design 4.5).
 *
 * Exports sc_memory_test_table / sc_memory_test_table_count for the
 * registry. No stdio, no malloc, no VLA, no system <string.h>: the
 * "string.h" picked up via -Iscstd is the project's own header, and
 * all comparisons use sc_* primitives or hand loops.
 */

#include "test_harness.h"

#include "memory.h"

#include <stddef.h>

/* 256-byte pattern arrays live in static storage, not VLAs. */
static unsigned char sc_mem_pattern[256];
static unsigned char sc_mem_dst[256 + 64];
static unsigned char sc_mem_src[256 + 64];
static unsigned char sc_mem_ref[256 + 64];
static unsigned char sc_mem_tmp[256 + 64];

static void sc_memory_fixture_fill(void)
{
    size_t i;

    for (i = 0u; i < sizeof(sc_mem_pattern); ++i) {
        sc_mem_pattern[i] = (unsigned char)i;
    }
    for (i = 0u; i < sizeof(sc_mem_dst); ++i) {
        sc_mem_dst[i] = (unsigned char)0xaau;
        sc_mem_src[i] = (unsigned char)0x55u;
        sc_mem_ref[i] = (unsigned char)0xaau;
    }
}

/* --- sc_memcpy ------------------------------------------------------- */

static void sc_test_memcpy_forward(void)
{
    sc_memory_fixture_fill();

    sc_memcpy(sc_mem_dst, sc_mem_src, 128u);
    SC_TEST_ASSERT(sc_memcmp(sc_mem_dst, sc_mem_src, 128u) == 0);
    /* Bytes past size in dst untouched: verify against the reference. */
    SC_TEST_ASSERT(sc_memcmp(sc_mem_dst + 128, sc_mem_ref + 128,
                             sizeof(sc_mem_dst) - 128u) == 0);
}

static void sc_test_memcpy_byte_exact(void)
{
    size_t i;

    sc_memory_fixture_fill();

    sc_memcpy(sc_mem_dst, sc_mem_pattern, sizeof(sc_mem_pattern));
    for (i = 0u; i < sizeof(sc_mem_pattern); ++i) {
        if (sc_mem_dst[i] != (unsigned char)i) {
            SC_TEST_ASSERT(0);
            return;
        }
    }
}

static void sc_test_memcpy_zero_size(void)
{
    sc_memory_fixture_fill();

    SC_TEST_ASSERT(sc_memcpy(sc_mem_dst, sc_mem_src, 0u) == sc_mem_dst);
    SC_TEST_ASSERT(sc_memcmp(sc_mem_dst, sc_mem_ref,
                             sizeof(sc_mem_dst)) == 0); /* nothing written */

    /* Zero size: even NULL pointers must be safe. */
    SC_TEST_ASSERT(sc_memcpy(NULL, NULL, 0u) == NULL);
}

/* --- sc_memcmp ------------------------------------------------------- */

static void sc_test_memcmp_equal_and_sign(void)
{
    unsigned char a[4];
    unsigned char b[4];

    a[0] = 0x00u; a[1] = 0x80u; a[2] = 0x01u; a[3] = 0xffu;
    b[0] = 0x00u; b[1] = 0x80u; b[2] = 0x01u; b[3] = 0xffu;
    SC_TEST_ASSERT(sc_memcmp(a, b, 4u) == 0);

    /* Unsigned comparison: 0x80 > 0x01 in unsigned char order. */
    a[1] = 0x80u;
    b[1] = 0x01u;
    SC_TEST_ASSERT(sc_memcmp(a, b, 4u) > 0);
    SC_TEST_ASSERT(sc_memcmp(b, a, 4u) < 0);

    /* Stop at first mismatch with a real common prefix: bytes diverge
     * at index 1, so size 1 is equal and size 2 already differs.
     * This proves no reads past size. */
    SC_TEST_ASSERT(sc_memcmp(a, b, 1u) == 0);
    SC_TEST_ASSERT(sc_memcmp(a, b, 2u) != 0);

    /* Common 2-byte prefix with divergence later: equal for size 2. */
    {
        unsigned char c[4];
        unsigned char d[4];
        c[0] = 0x11u; c[1] = 0x22u; c[2] = 0x33u; c[3] = 0x44u;
        d[0] = 0x11u; d[1] = 0x22u; d[2] = 0x99u; d[3] = 0x00u;
        SC_TEST_ASSERT(sc_memcmp(c, d, 2u) == 0);
        SC_TEST_ASSERT(sc_memcmp(c, d, 3u) != 0);
        SC_TEST_ASSERT(sc_memcmp(c, d, 4u) != 0);
    }
}

static void sc_test_memcmp_zero_size(void)
{
    SC_TEST_ASSERT(sc_memcmp(NULL, NULL, 0u) == 0);
}

/* --- sc_memmove overlap in every direction --------------------------- */

static void sc_test_memmove_forward_overlap(void)
{
    /* dst < src, overlapping: forward direction must be used. */
    sc_memory_fixture_fill();
    sc_memcpy(sc_mem_src, sc_mem_pattern, sizeof(sc_mem_pattern));

    sc_memmove(sc_mem_src + 1, sc_mem_src, 255u);
    SC_TEST_ASSERT(sc_memcmp(sc_mem_src + 1, sc_mem_pattern, 255u) == 0);
    SC_TEST_ASSERT(sc_mem_src[0] == 0x00u); /* first byte preserved */
}

static void sc_test_memmove_backward_overlap(void)
{
    /* dst > src, overlapping: backward direction must be used. */
    sc_memory_fixture_fill();
    sc_memcpy(sc_mem_src, sc_mem_pattern, sizeof(sc_mem_pattern));

    sc_memmove(sc_mem_src, sc_mem_src + 1, 255u);
    SC_TEST_ASSERT(sc_memcmp(sc_mem_src, sc_mem_pattern + 1, 255u) == 0);
    SC_TEST_ASSERT(sc_mem_src[255] == 0xffu); /* last byte preserved */
}

static void sc_test_memmove_exact_overlap(void)
{
    /* dst == src: no-op, contents unchanged. */
    sc_memory_fixture_fill();
    sc_memcpy(sc_mem_src, sc_mem_pattern, sizeof(sc_mem_pattern));

    sc_memmove(sc_mem_src, sc_mem_src, sizeof(sc_mem_pattern));
    SC_TEST_ASSERT(sc_memcmp(sc_mem_src, sc_mem_pattern,
                             sizeof(sc_mem_pattern)) == 0);
}

static void sc_test_memmove_full_pattern_both_directions(void)
{
    /* Slide the full 0..255 pattern by +k and -k for several k and
     * verify byte-exact results: catches any wrong direction bug. */
    size_t k;

    for (k = 1u; k < 64u; k += 7u) {
        sc_memory_fixture_fill();
        sc_memcpy(sc_mem_tmp, sc_mem_pattern, sizeof(sc_mem_pattern));

        sc_memmove(sc_mem_tmp + k, sc_mem_tmp, 256u - k);
        SC_TEST_ASSERT(sc_memcmp(sc_mem_tmp + k, sc_mem_pattern,
                                 256u - k) == 0);

        sc_memory_fixture_fill();
        sc_memcpy(sc_mem_tmp, sc_mem_pattern, sizeof(sc_mem_pattern));

        sc_memmove(sc_mem_tmp, sc_mem_tmp + k, 256u - k);
        SC_TEST_ASSERT(sc_memcmp(sc_mem_tmp, sc_mem_pattern + k,
                                 256u - k) == 0);
    }
}

static void sc_test_memmove_zero_size(void)
{
    sc_memory_fixture_fill();

    SC_TEST_ASSERT(sc_memmove(sc_mem_dst, sc_mem_src, 0u) == sc_mem_dst);
    SC_TEST_ASSERT(sc_memcmp(sc_mem_dst, sc_mem_ref,
                             sizeof(sc_mem_dst)) == 0);
    SC_TEST_ASSERT(sc_memmove(NULL, NULL, 0u) == NULL);
}

/* --- sc_memset ------------------------------------------------------- */

static void sc_test_memset(void)
{
    size_t i;

    sc_memory_fixture_fill();

    sc_memset(sc_mem_dst, 0x3c, 200u);
    for (i = 0u; i < 200u; ++i) {
        if (sc_mem_dst[i] != 0x3cu) {
            SC_TEST_ASSERT(0);
            return;
        }
    }
    /* Bytes past size untouched: compare the untouched tail region. */
    SC_TEST_ASSERT(sc_memcmp(sc_mem_dst + 200, sc_mem_ref + 200,
                             sizeof(sc_mem_dst) - 200u) == 0);
    SC_TEST_ASSERT(sc_memset(sc_mem_dst, 0x3c, 0u) == sc_mem_dst);
}

/* --- checked arithmetic ---------------------------------------------- */

static void sc_test_checked_add(void)
{
    size_t result = 1u;

    SC_TEST_ASSERT(sc_checked_add(1u, 2u, &result));
    SC_TEST_ASSERT(result == 3u);

    SC_TEST_ASSERT(sc_checked_add(SIZE_MAX, 0u, &result));
    SC_TEST_ASSERT(result == SIZE_MAX);

    SC_TEST_ASSERT(sc_checked_add(SIZE_MAX / 2u, SIZE_MAX / 2u + 1u,
                                  &result));
    SC_TEST_ASSERT(result == SIZE_MAX);

    SC_TEST_ASSERT(!sc_checked_add(SIZE_MAX, 1u, &result));
    SC_TEST_ASSERT(!sc_checked_add(SIZE_MAX / 2u, SIZE_MAX / 2u + 2u,
                                    &result));
    SC_TEST_ASSERT(!sc_checked_add(1u, SIZE_MAX, &result));
    /* 0 + SIZE_MAX does not overflow: valid. */
    SC_TEST_ASSERT(sc_checked_add(0u, SIZE_MAX, &result));
    SC_TEST_ASSERT(result == SIZE_MAX);
}

static void sc_test_checked_mul(void)
{
    size_t result = 1u;

    SC_TEST_ASSERT(sc_checked_mul(3u, 4u, &result));
    SC_TEST_ASSERT(result == 12u);

    SC_TEST_ASSERT(sc_checked_mul(0u, SIZE_MAX, &result));
    SC_TEST_ASSERT(result == 0u);

    SC_TEST_ASSERT(sc_checked_mul(1u, SIZE_MAX, &result));
    SC_TEST_ASSERT(result == SIZE_MAX);

    SC_TEST_ASSERT(!sc_checked_mul(2u, SIZE_MAX / 2u + 1u, &result));
    SC_TEST_ASSERT(!sc_checked_mul(SIZE_MAX, 2u, &result));
    SC_TEST_ASSERT(!sc_checked_mul(SIZE_MAX, SIZE_MAX, &result));
    SC_TEST_ASSERT(!sc_checked_mul(3u, SIZE_MAX, &result));
}

static void sc_test_checked_align_up(void)
{
    size_t result = 0u;

    /* Alignment 0 and non-power-of-two rejected. */
    SC_TEST_ASSERT(!sc_checked_align_up(8u, 0u, &result));
    SC_TEST_ASSERT(!sc_checked_align_up(8u, 3u, &result));
    SC_TEST_ASSERT(!sc_checked_align_up(8u, 96u, &result));
    SC_TEST_ASSERT(!sc_checked_align_up(8u, 12u, &result));

    /* Valid alignments. */
    SC_TEST_ASSERT(sc_checked_align_up(0u, 8u, &result));
    SC_TEST_ASSERT(result == 0u);

    SC_TEST_ASSERT(sc_checked_align_up(8u, 8u, &result));
    SC_TEST_ASSERT(result == 8u);

    SC_TEST_ASSERT(sc_checked_align_up(9u, 8u, &result));
    SC_TEST_ASSERT(result == 16u);

    SC_TEST_ASSERT(sc_checked_align_up(1u, 4u, &result));
    SC_TEST_ASSERT(result == 4u);

    SC_TEST_ASSERT(sc_checked_align_up(13u, 16u, &result));
    SC_TEST_ASSERT(result == 16u);

    /* Edge: SIZE_MAX-1 aligned to 8 rounds past SIZE_MAX → false. */
    SC_TEST_ASSERT(!sc_checked_align_up(SIZE_MAX - 1u, 8u, &result));
    /* SIZE_MAX is odd: any alignment > 1 rounds past → false. */
    SC_TEST_ASSERT(!sc_checked_align_up(SIZE_MAX, 2u, &result));
    /* Already aligned to 1 stays. */
    SC_TEST_ASSERT(sc_checked_align_up(SIZE_MAX, 1u, &result));
    SC_TEST_ASSERT(result == SIZE_MAX);
    /* SIZE_MAX-7 is a multiple of 8: stays. */
    SC_TEST_ASSERT(sc_checked_align_up(SIZE_MAX - 7u, 8u, &result));
    SC_TEST_ASSERT(result == SIZE_MAX - 7u);
}

/* --- table ------------------------------------------------------------ */

const SC_Test sc_memory_test_table[] = {
    {"memcpy_forward", sc_test_memcpy_forward},
    {"memcpy_byte_exact", sc_test_memcpy_byte_exact},
    {"memcpy_zero_size", sc_test_memcpy_zero_size},
    {"memcmp_equal_and_sign", sc_test_memcmp_equal_and_sign},
    {"memcmp_zero_size", sc_test_memcmp_zero_size},
    {"memmove_forward_overlap", sc_test_memmove_forward_overlap},
    {"memmove_backward_overlap", sc_test_memmove_backward_overlap},
    {"memmove_exact_overlap", sc_test_memmove_exact_overlap},
    {"memmove_pattern_both_directions",
     sc_test_memmove_full_pattern_both_directions},
    {"memmove_zero_size", sc_test_memmove_zero_size},
    {"memset_bounded", sc_test_memset},
    {"checked_add", sc_test_checked_add},
    {"checked_mul", sc_test_checked_mul},
    {"checked_align_up", sc_test_checked_align_up},
};

const size_t sc_memory_test_table_count =
    sizeof(sc_memory_test_table) / sizeof(sc_memory_test_table[0]);
