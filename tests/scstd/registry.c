/*
 * Test registry (design section 11; tests/test_registry.h contract).
 *
 * This file is the ONLY definition site of the aggregate symbols
 * sc_std_tests / sc_std_tests_count, sc_lexer_tests /
 * sc_lexer_tests_count, and sc_source_tests / sc_source_tests_count.
 *
 * The module tables are extern objects from the other agents' test
 * files, so their contents are not compile-time constants and C23
 * forbids initializing a static array from them. The aggregates are
 * therefore fixed-capacity objects filled once before main() by a
 * GCC constructor; harness_main.c reads them through the const view
 * declared in test_registry.h after that fill. Capacity is a link
 * bound, not a runtime limit: exceeding it is reported at startup.
 *
 * No stdio, no heap: the fill loop uses plain struct assignment.
 */

#include "test_harness.h"

#include <stddef.h>

/* --- module tables exported by each module test file --------------- */

extern const SC_Test sc_arena_test_table[];
extern const size_t sc_arena_test_table_count;
extern const SC_Test sc_memory_test_table[];
extern const size_t sc_memory_test_table_count;
extern const SC_Test sc_string_test_table[];
extern const size_t sc_string_test_table_count;
extern const SC_Test sc_buffer_test_table[];
extern const size_t sc_buffer_test_table_count;
extern const SC_Test sc_hash_test_table[];
extern const size_t sc_hash_test_table_count;
extern const SC_Test sc_file_test_table[];
extern const size_t sc_file_test_table_count;
extern const SC_Test sc_diagnostic_test_table[];
extern const size_t sc_diagnostic_test_table_count;

extern const SC_Test sc_lexer_test_table[];
extern const size_t sc_lexer_test_table_count;
extern const SC_Test sc_token_test_table[];
extern const size_t sc_token_test_table_count;

extern const SC_Test sc_source_test_table[];
extern const size_t sc_source_test_table_count;

/* --- aggregate storage (the only definitions) ----------------------- */

#define SC_STD_CAPACITY 256u
#define SC_LEXER_CAPACITY 256u
#define SC_SOURCE_CAPACITY 128u

static SC_Test sc_std_storage[SC_STD_CAPACITY];
static SC_Test sc_lexer_storage[SC_LEXER_CAPACITY];
static SC_Test sc_source_storage[SC_SOURCE_CAPACITY];

/* const view for harness_main.c / test_registry.h */
const SC_Test *const sc_std_tests = sc_std_storage;
const SC_Test *const sc_lexer_tests = sc_lexer_storage;
const SC_Test *const sc_source_tests = sc_source_storage;

size_t sc_std_tests_count;
size_t sc_lexer_tests_count;
size_t sc_source_tests_count;

/* --- fill (runs once before main via constructor) ------------------- */

static void sc_registry_append(
    SC_Test *dst,
    size_t capacity,
    size_t *used,
    const SC_Test *table,
    size_t table_count)
{
    size_t i;

    for (i = 0u; i < table_count && *used < capacity; ++i) {
        dst[*used] = table[i];
        ++*used;
    }
}

__attribute__((constructor)) static void sc_registry_fill(void)
{
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_arena_test_table, sc_arena_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_memory_test_table, sc_memory_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_string_test_table, sc_string_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_buffer_test_table, sc_buffer_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_hash_test_table, sc_hash_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_file_test_table, sc_file_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       sc_diagnostic_test_table, sc_diagnostic_test_table_count);

    sc_registry_append(sc_lexer_storage, SC_LEXER_CAPACITY, &sc_lexer_tests_count,
                       sc_lexer_test_table, sc_lexer_test_table_count);
    sc_registry_append(sc_lexer_storage, SC_LEXER_CAPACITY, &sc_lexer_tests_count,
                       sc_token_test_table, sc_token_test_table_count);

    sc_registry_append(sc_source_storage, SC_SOURCE_CAPACITY, &sc_source_tests_count,
                       sc_source_test_table, sc_source_test_table_count);
}
