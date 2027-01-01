/*
 * Test registry (design section 11; tests/test_registry.h contract).
 *
 * This file is the ONLY definition site of the aggregate symbols
 * sc_std_tests / sc_std_tests_count, sc_lexer_tests /
 * sc_lexer_tests_count, sc_source_tests / sc_source_tests_count,
 * sc_preprocessor_tests / sc_preprocessor_tests_count, and
 * sc_types_tests / sc_types_tests_count.
 *
 * The module tables are extern objects from the other agents' test
 * files, so their contents are not compile-time constants and C23
 * forbids initializing a static array from them. The aggregates are
 * therefore fixed-capacity objects filled once before main() by a
 * GCC constructor; harness_main.c reads them through the const view
 * declared in test_registry.h after that fill. Capacity is a link
 * bound, not a runtime limit: exceeding it is reported at startup
 * with a direct write(2) — a truncated suite must be visible, never
 * silently dropped.
 *
 * No stdio, no heap: the fill loop uses plain struct assignment.
 */

#include "test_harness.h"

#include <stddef.h>
#include <unistd.h>

/* --- module tables exported by each module test file --------------- */

extern const SC_Test sc_regalloc_test_table[];
extern const size_t sc_regalloc_test_table_count;
extern const SC_Test sc_instruction_test_table[];
extern const size_t sc_instruction_test_table_count;
extern const SC_Test sc_assembly_test_table[];
extern const size_t sc_assembly_test_table_count;
extern const SC_Test sc_target_test_table[];
extern const size_t sc_target_test_table_count;
extern const SC_Test sc_select_test_table[];
extern const size_t sc_select_test_table_count;
extern const SC_Test sc_effects_test_table[];
extern const size_t sc_effects_test_table_count;
extern const SC_Test sc_expression_test_table[];
extern const size_t sc_expression_test_table_count;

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

extern const SC_Test sc_interner_test_table[];
extern const size_t sc_interner_test_table_count;
extern const SC_Test sc_macro_test_table[];
extern const size_t sc_macro_test_table_count;
extern const SC_Test sc_pp_expr_test_table[];
extern const size_t sc_pp_expr_test_table_count;
extern const SC_Test sc_preprocessor_test_table[];
extern const size_t sc_preprocessor_test_table_count;

extern const SC_Test sc_type_test_table[];
extern const size_t sc_type_test_table_count;
extern const SC_Test sc_symbol_test_table[];
extern const size_t sc_symbol_test_table_count;
extern const SC_Test sc_semantic_test_table[];
extern const size_t sc_semantic_test_table_count;

extern const SC_Test sc_declarator_test_table[];
extern const size_t sc_declarator_test_table_count;
extern const SC_Test sc_parser_test_table[];
extern const size_t sc_parser_test_table_count;

extern const SC_Test sc_process_test_table[];
extern const size_t sc_process_test_table_count;
extern const SC_Test sc_manifest_test_table[];
extern const size_t sc_manifest_test_table_count;
extern const SC_Test sc_adapter_test_table[];
extern const size_t sc_adapter_test_table_count;
extern const SC_Test sc_differential_test_table[];
extern const size_t sc_differential_test_table_count;
extern const SC_Test sc_reduction_test_table[];
extern const size_t sc_reduction_test_table_count;
extern const SC_Test sc_config_test_table[];
extern const size_t sc_config_test_table_count;
extern const SC_Test sc_scheduler_test_table[];
extern const size_t sc_scheduler_test_table_count;
extern const SC_Test sc_reporting_test_table[];
extern const size_t sc_reporting_test_table_count;
extern const SC_Test sc_storage_test_table[];
extern const size_t sc_storage_test_table_count;
extern const SC_Test sc_generator_test_table[];
extern const size_t sc_generator_test_table_count;

/* Overflow latch (review board W4-R5): the stderr report stays, and
 * the count lets harness_main fail the run loudly. Prototype in
 * tests/test_registry.h. */
static size_t sc_registry_overflow_latch;

size_t sc_registry_overflow_count(void); /* prototype first */

size_t sc_registry_overflow_count(void)
{
    return sc_registry_overflow_latch;
}

/* --- aggregate storage (the only definitions) ----------------------- */

#define SC_STD_CAPACITY 256u
#define SC_LEXER_CAPACITY 256u
#define SC_SOURCE_CAPACITY 128u
#define SC_PREPROCESSOR_CAPACITY 512u
#define SC_TYPES_CAPACITY 256u
#define SC_PARSER_CAPACITY 256u
#define SC_CTEST_CAPACITY 256u
#define SC_BACKEND_CAPACITY 256u

static SC_Test sc_std_storage[SC_STD_CAPACITY];
static SC_Test sc_lexer_storage[SC_LEXER_CAPACITY];
static SC_Test sc_source_storage[SC_SOURCE_CAPACITY];
static SC_Test sc_preprocessor_storage[SC_PREPROCESSOR_CAPACITY];
static SC_Test sc_types_storage[SC_TYPES_CAPACITY];
static SC_Test sc_parser_storage[SC_PARSER_CAPACITY];
static SC_Test sc_ctest_storage[SC_CTEST_CAPACITY];
static SC_Test sc_backend_storage[SC_BACKEND_CAPACITY];

/* const view for harness_main.c / test_registry.h */
const SC_Test *const sc_std_tests = sc_std_storage;
const SC_Test *const sc_lexer_tests = sc_lexer_storage;
const SC_Test *const sc_source_tests = sc_source_storage;
const SC_Test *const sc_preprocessor_tests = sc_preprocessor_storage;
const SC_Test *const sc_types_tests = sc_types_storage;
const SC_Test *const sc_parser_tests = sc_parser_storage;
const SC_Test *const sc_ctest_tests = sc_ctest_storage;
const SC_Test *const sc_backend_tests = sc_backend_storage;

size_t sc_std_tests_count;
size_t sc_lexer_tests_count;
size_t sc_source_tests_count;
size_t sc_preprocessor_tests_count;
size_t sc_types_tests_count;
size_t sc_parser_tests_count;
size_t sc_ctest_tests_count;
size_t sc_backend_tests_count;

/* --- fill (runs once before main via constructor) ------------------- */

static void sc_registry_report_overflow(const char *suite, size_t capacity)
{
    static const char msg_a[] = "FATAL: test registry capacity ";
    static const char msg_b[] = " exceeded for suite '";
    static const char msg_c[] = "': excess tests DROPPED. Raise the"
                                " capacity constant.\n";
    char buf[192];
    char digits[12];
    size_t digit_count = 0u;
    size_t value = capacity;
    size_t used = 0u;
    size_t i;

    do {
        digits[digit_count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u && digit_count < sizeof(digits));

    for (i = 0u; i + 1u < sizeof(msg_a) && used < sizeof(buf); ++i) {
        buf[used++] = msg_a[i];
    }
    while (digit_count != 0u && used < sizeof(buf)) {
        buf[used++] = digits[--digit_count];
    }
    for (i = 0u; i + 1u < sizeof(msg_b) && used < sizeof(buf); ++i) {
        buf[used++] = msg_b[i];
    }
    for (i = 0u; suite[i] != '\0' && used < sizeof(buf); ++i) {
        buf[used++] = suite[i];
    }
    for (i = 0u; i + 1u < sizeof(msg_c) && used < sizeof(buf); ++i) {
        buf[used++] = msg_c[i];
    }
    (void)!write(2, buf, used);
}

static void sc_registry_append(
    SC_Test *dst,
    size_t capacity,
    size_t *used,
    const char *suite,
    const SC_Test *table,
    size_t table_count)
{
    size_t i;

    for (i = 0u; i < table_count; ++i) {
        if (*used >= capacity) {
            sc_registry_report_overflow(suite, capacity);
            /* The loud write(2) above is the primary signal; the
             * array is full, so no sentinel fits — the stderr report
             * is the contract here, and the capacity constants are
             * sized with checked headroom (scstd 83/256, lexer 48/256,
             * source 22/128, the preprocessor aggregate at 259/512,
             * the types aggregate at 92/256, the parser aggregate at
             * 117/256, and the ctest aggregate at 100/256 as of the
             * wave 4 review close) */
            ++sc_registry_overflow_latch;
            return;
        }
        dst[*used] = table[i];
        ++*used;
    }
}

__attribute__((constructor)) static void sc_registry_fill(void)
{
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_arena_test_table,
                       sc_arena_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_memory_test_table,
                       sc_memory_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_string_test_table,
                       sc_string_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_buffer_test_table,
                       sc_buffer_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_hash_test_table,
                       sc_hash_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_file_test_table,
                       sc_file_test_table_count);
    sc_registry_append(sc_std_storage, SC_STD_CAPACITY, &sc_std_tests_count,
                       "scstd", sc_diagnostic_test_table,
                       sc_diagnostic_test_table_count);

    sc_registry_append(sc_lexer_storage, SC_LEXER_CAPACITY,
                       &sc_lexer_tests_count, "lexer", sc_lexer_test_table,
                       sc_lexer_test_table_count);
    sc_registry_append(sc_lexer_storage, SC_LEXER_CAPACITY,
                       &sc_lexer_tests_count, "lexer", sc_token_test_table,
                       sc_token_test_table_count);

    sc_registry_append(sc_source_storage, SC_SOURCE_CAPACITY,
                       &sc_source_tests_count, "source",
                       sc_source_test_table, sc_source_test_table_count);

    sc_registry_append(sc_preprocessor_storage, SC_PREPROCESSOR_CAPACITY,
                       &sc_preprocessor_tests_count, "interner",
                       sc_interner_test_table,
                       sc_interner_test_table_count);
    sc_registry_append(sc_preprocessor_storage, SC_PREPROCESSOR_CAPACITY,
                       &sc_preprocessor_tests_count, "macro",
                       sc_macro_test_table, sc_macro_test_table_count);
    sc_registry_append(sc_preprocessor_storage, SC_PREPROCESSOR_CAPACITY,
                       &sc_preprocessor_tests_count, "pp_expr",
                       sc_pp_expr_test_table, sc_pp_expr_test_table_count);
    sc_registry_append(sc_preprocessor_storage, SC_PREPROCESSOR_CAPACITY,
                       &sc_preprocessor_tests_count, "preprocessor",
                       sc_preprocessor_test_table,
                       sc_preprocessor_test_table_count);

    sc_registry_append(sc_types_storage, SC_TYPES_CAPACITY,
                       &sc_types_tests_count, "type",
                       sc_type_test_table, sc_type_test_table_count);
    sc_registry_append(sc_types_storage, SC_TYPES_CAPACITY,
                       &sc_types_tests_count, "symbol",
                       sc_symbol_test_table, sc_symbol_test_table_count);
    sc_registry_append(sc_types_storage, SC_TYPES_CAPACITY,
                       &sc_types_tests_count, "semantic",
                       sc_semantic_test_table, sc_semantic_test_table_count);

    sc_registry_append(sc_parser_storage, SC_PARSER_CAPACITY,
                       &sc_parser_tests_count, "declarator",
                       sc_declarator_test_table,
                       sc_declarator_test_table_count);
    sc_registry_append(sc_parser_storage, SC_PARSER_CAPACITY,
                       &sc_parser_tests_count, "parser",
                       sc_parser_test_table, sc_parser_test_table_count);

    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "regalloc",
                       sc_regalloc_test_table,
                       sc_regalloc_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "instruction",
                       sc_instruction_test_table,
                       sc_instruction_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "assembly",
                       sc_assembly_test_table,
                       sc_assembly_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "target",
                       sc_target_test_table,
                       sc_target_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "select",
                       sc_select_test_table,
                       sc_select_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "effects",
                       sc_effects_test_table,
                       sc_effects_test_table_count);
    sc_registry_append(sc_backend_storage, SC_BACKEND_CAPACITY,
                       &sc_backend_tests_count, "expression",
                       sc_expression_test_table,
                       sc_expression_test_table_count);

    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "process",
                       sc_process_test_table,
                       sc_process_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "manifest",
                       sc_manifest_test_table,
                       sc_manifest_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "adapter",
                       sc_adapter_test_table,
                       sc_adapter_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "differential",
                       sc_differential_test_table,
                       sc_differential_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "reduction",
                       sc_reduction_test_table,
                       sc_reduction_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "config",
                       sc_config_test_table,
                       sc_config_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "scheduler",
                       sc_scheduler_test_table,
                       sc_scheduler_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "reporting",
                       sc_reporting_test_table,
                       sc_reporting_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "storage",
                       sc_storage_test_table,
                       sc_storage_test_table_count);
    sc_registry_append(sc_ctest_storage, SC_CTEST_CAPACITY,
                       &sc_ctest_tests_count, "generator",
                       sc_generator_test_table,
                       sc_generator_test_table_count);
}
