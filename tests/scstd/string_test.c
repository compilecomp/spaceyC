/*
 * tests/scstd/string_test.c — string primitive tests (design 4.6).
 *
 * Exports sc_string_test_table / sc_string_test_table_count for the
 * registry. FNV-1a 64 reference vectors verified externally:
 *   ""           → 0xcbf29ce484222325
 *   "a"          → 0xaf63dc4c8601ec8c
 *   "abc"        → 0xe71fa2190541574b
 *   "foobar"     → 0x85944171f73967e8
 *   "hello world"→ 0x779a65e7023cd2e7
 *
 * No stdio, no malloc, no VLA, no system <string.h> (the -Iscstd
 * "string.h" is the project's own). All checks via harness macros.
 */

#include "test_harness.h"

#include "string.h"

#include <stddef.h>

static const char sc_str_empty[] = "";
static const char sc_str_a[] = "a";
static const char sc_str_abc[] = "abc";
static const char sc_str_foobar[] = "foobar";
static const char sc_str_hello[] = "hello world";
static const char sc_str_hello_long[] = "hello world, and more text";
static const char sc_str_abcd[] = "abcd";

static void sc_test_strlen(void)
{
    SC_TEST_ASSERT(sc_strlen((SC_String){sc_str_empty, 0u}) == 0u);
    SC_TEST_ASSERT(sc_strlen((SC_String){sc_str_abc, 3u}) == 3u);
    /* Explicit length is authoritative: 2 of 3 chars. */
    SC_TEST_ASSERT(sc_strlen((SC_String){sc_str_abc, 2u}) == 2u);
}

static void sc_test_str_equal(void)
{
    /* Equal: same bytes and lengths. */
    SC_TEST_ASSERT(sc_str_equal(
        (SC_String){sc_str_abc, 3u}, (SC_String){sc_str_abc, 3u}));
    /* Equal across different storage with same content. */
    SC_TEST_ASSERT(sc_str_equal(
        (SC_String){sc_str_abc, 3u}, (SC_String){sc_str_abcd, 3u}));
    /* Length differs first: never reads bytes. */
    SC_TEST_ASSERT(!sc_str_equal(
        (SC_String){sc_str_abc, 3u}, (SC_String){sc_str_abcd, 4u}));
    /* Same length, different bytes. */
    SC_TEST_ASSERT(!sc_str_equal(
        (SC_String){sc_str_a, 1u}, (SC_String){sc_str_abc + 1, 1u}));
    /* Both empty: equal even with NULL data. */
    SC_TEST_ASSERT(sc_str_equal(
        (SC_String){NULL, 0u}, (SC_String){NULL, 0u}));
    SC_TEST_ASSERT(sc_str_equal(
        (SC_String){sc_str_empty, 0u}, (SC_String){NULL, 0u}));
    /* Length 0 vs 1: differ. */
    SC_TEST_ASSERT(!sc_str_equal(
        (SC_String){sc_str_empty, 0u}, (SC_String){sc_str_a, 1u}));
}

static void sc_test_hash_string_vectors(void)
{
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_empty, 0u}),
        0xcbf29ce484222325ull);
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_a, 1u}),
        0xaf63dc4c8601ec8cull);
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_abc, 3u}),
        0xe71fa2190541574bull);
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_foobar, 6u}),
        0x85944171f73967e8ull);
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_hello, 11u}),
        0x779a65e7023cd2e7ull);
    /* Exact bytes only: hashing a prefix must stop at the length. */
    SC_TEST_ASSERT_EQ_U64(
        sc_hash_string((SC_String){sc_str_hello_long, 11u}),
        0x779a65e7023cd2e7ull);
}

static void sc_test_str_slice(void)
{
    SC_String s = {sc_str_hello, 11u};
    SC_String out;

    out = sc_str_slice(s, 0u, 11u);
    SC_TEST_ASSERT(out.data == sc_str_hello && out.length == 11u);

    out = sc_str_slice(s, 6u, 5u);
    SC_TEST_ASSERT(out.data == sc_str_hello + 6 && out.length == 5u);

    out = sc_str_slice(s, 11u, 0u);
    SC_TEST_ASSERT(out.data == sc_str_hello + 11 && out.length == 0u);

    /* Out of range: offset > length. */
    out = sc_str_slice(s, 12u, 0u);
    SC_TEST_ASSERT(out.data == NULL && out.length == 0u);
    /* Out of range: offset+length exceeds. */
    out = sc_str_slice(s, 10u, 2u);
    SC_TEST_ASSERT(out.data == NULL && out.length == 0u);
    out = sc_str_slice(s, 0u, 12u);
    SC_TEST_ASSERT(out.data == NULL && out.length == 0u);
    /* Checked arithmetic: huge offset must not wrap into range. */
    out = sc_str_slice(s, SIZE_MAX, 0u);
    SC_TEST_ASSERT(out.data == NULL && out.length == 0u);
    out = sc_str_slice(s, SIZE_MAX, SIZE_MAX);
    SC_TEST_ASSERT(out.data == NULL && out.length == 0u);
}

static void sc_test_str_starts_with(void)
{
    SC_String s = {sc_str_hello, 11u};

    SC_TEST_ASSERT(sc_str_starts_with(
        s, (SC_String){sc_str_hello, 5u})); /* "hello" */
    SC_TEST_ASSERT(sc_str_starts_with(s, s)); /* full self-prefix */
    SC_TEST_ASSERT(sc_str_starts_with(
        s, (SC_String){sc_str_empty, 0u})); /* empty prefix */

    /* Longer prefix never matches. */
    SC_TEST_ASSERT(!sc_str_starts_with(
        s, (SC_String){sc_str_hello_long, 27u}));
    /* Diverging prefix. */
    SC_TEST_ASSERT(!sc_str_starts_with(
        s, (SC_String){sc_str_abc, 3u}));
    /* Shared start "hello w" (7 bytes) IS a prefix of "hello world". */
    SC_TEST_ASSERT(sc_str_starts_with(
        s, (SC_String){sc_str_hello_long, 7u}));
    /* 8 bytes ("hello wo") is also a prefix; full long string is not. */
    SC_TEST_ASSERT(sc_str_starts_with(
        s, (SC_String){sc_str_hello_long, 8u}));
}

static void sc_test_str_to_cstr(void)
{
    char buf[8];

    /* Exact capacity: length + 1. */
    SC_TEST_ASSERT(sc_str_to_cstr((SC_String){sc_str_abc, 3u}, buf, 4u));
    SC_TEST_ASSERT(buf[0] == 'a' && buf[1] == 'b' && buf[2] == 'c');
    SC_TEST_ASSERT(buf[3] == '\0');

    /* Larger capacity fine; NUL placed at length. */
    SC_TEST_ASSERT(sc_str_to_cstr((SC_String){sc_str_abc, 3u}, buf, 8u));
    SC_TEST_ASSERT(buf[3] == '\0');

    /* Too small: capacity == length is rejected (needs +1 for NUL). */
    SC_TEST_ASSERT(!sc_str_to_cstr((SC_String){sc_str_abc, 3u}, buf, 3u));
    SC_TEST_ASSERT(!sc_str_to_cstr((SC_String){sc_str_abc, 3u}, buf, 2u));
    SC_TEST_ASSERT(!sc_str_to_cstr((SC_String){sc_str_abc, 3u}, buf, 0u));

    /* Empty string needs exactly capacity 1. */
    SC_TEST_ASSERT(sc_str_to_cstr((SC_String){sc_str_empty, 0u}, buf, 1u));
    SC_TEST_ASSERT(buf[0] == '\0');
    SC_TEST_ASSERT(!sc_str_to_cstr((SC_String){sc_str_empty, 0u}, buf, 0u));

    /* NULL destination rejected. */
    SC_TEST_ASSERT(!sc_str_to_cstr((SC_String){sc_str_abc, 3u}, NULL, 32u));

    /* Embedded NUL is data: exact bytes copied, NUL appended after. */
    {
        const char with_nul[4] = {'x', '\0', 'y', 'z'};
        char out[5];
        SC_TEST_ASSERT(sc_str_to_cstr((SC_String){with_nul, 4u}, out, 5u));
        SC_TEST_ASSERT(out[0] == 'x' && out[1] == '\0' &&
                       out[2] == 'y' && out[3] == 'z' && out[4] == '\0');
    }
}

/* --- table ------------------------------------------------------------ */

const SC_Test sc_string_test_table[] = {
    {"strlen", sc_test_strlen},
    {"str_equal", sc_test_str_equal},
    {"hash_string_fnv_vectors", sc_test_hash_string_vectors},
    {"str_slice", sc_test_str_slice},
    {"str_starts_with", sc_test_str_starts_with},
    {"str_to_cstr", sc_test_str_to_cstr},
};

const size_t sc_string_test_table_count =
    sizeof(sc_string_test_table) / sizeof(sc_string_test_table[0]);
