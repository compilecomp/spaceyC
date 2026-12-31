/*
 * Storage unit tests (testing/storage/jsonl.c, result_store.c,
 * failure_store.c; architecture sections 13, 14).
 *
 * The jsonl escaper is the single serialization authority for every
 * stored record; the escaping battery drives every escape class.
 * The failure store round trip exercises the persistence contract:
 * a recorded failure must replay without the generator (original.c
 * preserved byte exact, failure.json readable back).
 */

#include "testing/include/platform.h"
#include "testing/include/result_store.h"
#include "testing/include/test_types.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "scstd/memory.h"
#include "test_harness.h"

#include <stddef.h>

/* Declared locally: the frozen testing/include surface owns no jsonl
 * contract (every consumer declares its prototypes the same way). */
bool ct_json_escape(SC_Buffer *buffer, const char *text);
bool ct_jsonl_run_record(const RunRecord *record, SC_Buffer *buffer);
bool ct_jsonl_failure_record(const FailureRecord *record,
                             SC_Buffer *buffer);

static size_t st_cstr_len(const char *s)
{
    size_t n = 0u;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static bool st_contains(const char *haystack, const char *needle)
{
    size_t h = st_cstr_len(haystack);
    size_t n = st_cstr_len(needle);
    size_t i;

    if (n == 0u) {
        return true;
    }
    for (i = 0u; i + n <= h; ++i) {
        size_t j;

        for (j = 0u; j < n; ++j) {
            if (haystack[i + j] != needle[j]) {
                break;
            }
        }
        if (j == n) {
            return true;
        }
    }
    return false;
}

static bool st_render_run(const RunRecord *record, const char *needle)
{
    SC_Arena arena;
    SC_Buffer buffer;
    SC_Bytes bytes;
    bool found;

    if (sc_arena_init(&arena, 0u, 0u) != SC_OK ||
        sc_buffer_init(&buffer, &arena, 0u) != SC_OK) {
        return false;
    }
    if (!ct_jsonl_run_record(record, &buffer)) {
        sc_arena_destroy(&arena);
        return false;
    }
    bytes = sc_buffer_bytes(&buffer);
    found = bytes.length != 0u && bytes.data != NULL &&
            st_contains((const char *)bytes.data, needle);
    sc_arena_destroy(&arena);
    return found;
}

static bool st_render_failure(const FailureRecord *record,
                              const char *needle)
{
    SC_Arena arena;
    SC_Buffer buffer;
    SC_Bytes bytes;
    bool found;

    if (sc_arena_init(&arena, 0u, 0u) != SC_OK ||
        sc_buffer_init(&buffer, &arena, 0u) != SC_OK) {
        return false;
    }
    if (!ct_jsonl_failure_record(record, &buffer)) {
        sc_arena_destroy(&arena);
        return false;
    }
    bytes = sc_buffer_bytes(&buffer);
    found = bytes.length != 0u && bytes.data != NULL &&
            st_contains((const char *)bytes.data, needle);
    sc_arena_destroy(&arena);
    return found;
}

static void jsonl_escape_battery(void)
{
    SC_Arena arena;
    SC_Buffer buffer;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_buffer_init(&buffer, &arena, 0u) == SC_OK);
    SC_TEST_ASSERT(ct_json_escape(&buffer, "plain"));
    {
        SC_Bytes b = sc_buffer_bytes(&buffer);

        SC_TEST_ASSERT_EQ_U64((uint64_t)b.length, 5u);
    }
    sc_buffer_reset(&buffer);

    /* Every escape class: quote, backslash, and the control bytes
     * through the \u00XX form (21 bytes for a"b\c\nd\te). */
    SC_TEST_ASSERT(ct_json_escape(&buffer, "a\"b\\c\nd\te"));
    {
        SC_Bytes b = sc_buffer_bytes(&buffer);

        SC_TEST_ASSERT_EQ_U64((uint64_t)b.length, 21u);
    }
    sc_buffer_reset(&buffer);

    /* Control bytes use \u00XX with lowercase hex. */
    SC_TEST_ASSERT(ct_json_escape(&buffer, "\x01"));
    {
        SC_Bytes b = sc_buffer_bytes(&buffer);
        const char *text = (const char *)b.data;

        SC_TEST_ASSERT_EQ_U64((uint64_t)b.length, 6u);
        SC_TEST_ASSERT(text != NULL && text[1] == 'u' &&
                       text[2] == '0' && text[3] == '0' &&
                       text[4] == '0' && text[5] == '1');
    }
    sc_arena_destroy(&arena);
}

static void jsonl_run_record_fields(void)
{
    RunRecord record;
    TestResult result;

    sc_memset(&result, 0, sizeof(result));
    result.test_id = "c23.lexical.pp_numbers";
    result.compiler = COMPILER_GCC;
    result.optimization = OPT_O2;
    result.status = TEST_STATUS_PASS;
    result.compiler_exit_code = 0;
    result.program_exit_code = 0;
    result.duration_ms = 14u;

    sc_memset(&record, 0, sizeof(record));
    record.run_id = "run-000001";
    record.job_id = 18u;
    record.result = result;

    SC_TEST_ASSERT(st_render_run(&record,
                                 "\"test_id\":\"c23.lexical"
                                 ".pp_numbers\""));
    SC_TEST_ASSERT(st_render_run(&record, "\"compiler\":\"gcc\""));
    SC_TEST_ASSERT(st_render_run(&record, "\"optimization\":\"O2\""));
    SC_TEST_ASSERT(st_render_run(&record, "\"status\":\"PASS\""));
    SC_TEST_ASSERT(st_render_run(&record, "\"duration_ms\":14"));
}

static void jsonl_failure_record_fields(void)
{
    FailureRecord record;

    sc_memset(&record, 0, sizeof(record));
    record.failure_id[0] = 'f';
    record.failure_id[1] = '1';
    record.failure_id[2] = '\0';
    record.test_id[0] = 't';
    record.test_id[1] = '\0';
    record.classification = FAIL_FRONTEND;
    record.compiler = COMPILER_CANDIDATE;
    record.optimization = OPT_O3;
    record.observed = TEST_STATUS_CRASH;
    record.confirmed = false;
    record.minimized = false;
    record.generator[0] = 'c';
    record.generator[1] = '\0';
    record.seed = 91827u;

    SC_TEST_ASSERT(st_render_failure(&record,
                                     "\"classification\":\"frontend\""));
    SC_TEST_ASSERT(st_render_failure(&record,
                                     "\"confirmed\":false"));
    SC_TEST_ASSERT(st_render_failure(&record, "\"seed\":91827"));
}

static void failure_store_round_trip(void)
{
    SC_Arena arena;
    FailureStore *store;
    FailureRecord record;
    FailureRecord loaded;
    const char *id = NULL;
    char *original = NULL;
    size_t original_size = 0u;
    bool ok;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&arena, 0u, 0u), (uint64_t)SC_OK);
    (void)platform_remove_tree("build/ct_storage_fixtures");
    store = failure_store_create("build/ct_storage_fixtures");
    SC_TEST_ASSERT(store != NULL);

    sc_memset(&record, 0, sizeof(record));
    record.classification = FAIL_FRONTEND;
    record.compiler = COMPILER_CANDIDATE;
    record.optimization = OPT_O2;
    record.observed = TEST_STATUS_FAIL;
    record.seed = 42u;
    id = failure_store_record(store, &record, "int broken[3+4];\n",
                              "candidate log line\n", "gcc log\n",
                              NULL);
    SC_TEST_ASSERT(id != NULL);

    ok = failure_store_load(store, id, &loaded, &original,
                              &original_size, &arena);
    SC_TEST_ASSERT(ok);
    SC_TEST_ASSERT(original != NULL);
    SC_TEST_ASSERT(st_contains(original, "int broken[3+4];"));
    SC_TEST_ASSERT_EQ_U64((uint64_t)loaded.seed, 42u);
    SC_TEST_ASSERT(loaded.classification == FAIL_FRONTEND);

    SC_TEST_ASSERT(failure_store_set_minimized(store, id,
                                               "int broken[7];"));
    ok = failure_store_load(store, id, &loaded, &original,
                              &original_size, &arena);
    SC_TEST_ASSERT(ok);
    SC_TEST_ASSERT(loaded.minimized);

    failure_store_destroy(store);
    (void)platform_remove_tree("build/ct_storage_fixtures");
    sc_arena_destroy(&arena);
}

static void result_store_appends(void)
{
    ResultStore *store;
    RunRecord record;
    size_t i;

    (void)platform_remove_tree("build/ct_store_fixtures");
    store = result_store_create("build/ct_store_fixtures", "run-unit",
                                NULL, NULL, NULL);
    SC_TEST_ASSERT(store != NULL);
    sc_memset(&record, 0, sizeof(record));
    record.run_id = "run-unit";
    for (i = 0u; i < 3u; ++i) {
        record.job_id = (uint64_t)i;
        SC_TEST_ASSERT(result_store_append(store, &record));
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)result_store_count(store), 3u);
    result_store_destroy(store);
    (void)platform_remove_tree("build/ct_store_fixtures");
}

const SC_Test sc_storage_test_table[] = {
    {"storage/jsonl_escape_battery", jsonl_escape_battery},
    {"storage/jsonl_run_record_fields", jsonl_run_record_fields},
    {"storage/jsonl_failure_record_fields", jsonl_failure_record_fields},
    {"storage/failure_round_trip", failure_store_round_trip},
    {"storage/result_store_appends", result_store_appends},
};

const size_t sc_storage_test_table_count =
    sizeof(sc_storage_test_table) / sizeof(sc_storage_test_table[0]);
