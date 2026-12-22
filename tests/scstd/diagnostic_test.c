/*
 * Diagnostic module tests (scstd/diagnostic.h; design 4.10).
 *
 * A capturing sink records kind, full location, message bytes, and
 * the user pointer into fixed caller storage so exact delivery is
 * verified without stdio. Counting behavior (errors, warnings, note
 * counted as neither), shutdown reset, the default-sink path
 * (stderr, verified crash-free plus counter side effects), emit
 * before any init, and a 600-byte message through the chunked write
 * fallback are all covered.
 *
 * The module is a single instance, so each test installs the sink it
 * needs and calls sc_diag_shutdown at the end (on all paths), which
 * also restores the pristine default state for the next test.
 */

#include "scstd/diagnostic.h"
#include "test_harness.h"

#include <stddef.h>

/* ---- capturing sink ---------------------------------------------------- */

#define CAPTURE_CAPACITY 8u

typedef struct {
    SC_DiagnosticKind kinds[CAPTURE_CAPACITY];
    SC_SourceLocation locations[CAPTURE_CAPACITY];
    SC_String messages[CAPTURE_CAPACITY];
    void *users[CAPTURE_CAPACITY];
    size_t count;
} Capture;

static Capture capture;

static void capturing_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                            SC_String message, void *user)
{
    if (capture.count < CAPTURE_CAPACITY) {
        capture.kinds[capture.count] = kind;
        capture.locations[capture.count] = location;
        capture.messages[capture.count] = message;
        capture.users[capture.count] = user;
    }
    ++capture.count;
}

static void capture_reset(void)
{
    for (size_t i = 0u; i < CAPTURE_CAPACITY; ++i) {
        capture.kinds[i] = SC_DIAG_NOTE;
        capture.locations[i] = (SC_SourceLocation){0u, 0u, 0u};
        capture.messages[i] = (SC_String){NULL, 0u};
        capture.users[i] = NULL;
    }
    capture.count = 0u;
}

static bool msg_equal(SC_String got, const char *expected)
{
    size_t len = 0u;

    while (expected[len] != '\0') {
        ++len;
    }
    if (got.length != len) {
        return false;
    }
    if (got.data == NULL) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        if (got.data[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

/* ---- tests ----------------------------------------------------------- */

static void diag_custom_sink_receives_exact_delivery(void)
{
    SC_Status status;
    static char marker = 'u';
    SC_SourceLocation loc = {7u, 12u, 3u};

    capture_reset();
    status = sc_diag_init(capturing_sink, &marker);
    SC_TEST_ASSERT(status == SC_OK);

    SC_String message = {"exact message", 13u};
    sc_diag_emit(SC_DIAG_ERROR, loc, message);

    SC_TEST_ASSERT_EQ_U64(capture.count, 1u);
    SC_TEST_ASSERT(capture.kinds[0] == SC_DIAG_ERROR);
    SC_TEST_ASSERT(capture.locations[0].file_id == 7u);
    SC_TEST_ASSERT(capture.locations[0].line == 12u);
    SC_TEST_ASSERT(capture.locations[0].column == 3u);
    SC_TEST_ASSERT(msg_equal(capture.messages[0], "exact message"));
    /* The message is caller-owned storage, streamed, never copied. */
    SC_TEST_ASSERT(capture.messages[0].data == message.data);
    SC_TEST_ASSERT(capture.users[0] == &marker);

    sc_diag_shutdown();
}

static void diag_counting_errors_and_warnings(void)
{
    SC_Status status;

    capture_reset();
    status = sc_diag_init(capturing_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    SC_String m = {"m", 1u};
    SC_SourceLocation nowhere = {0u, 0u, 0u};

    /* 2 errors + 1 warning: counts must read 2 / 1. */
    sc_diag_emit(SC_DIAG_ERROR, nowhere, m);
    sc_diag_emit(SC_DIAG_ERROR, nowhere, m);
    sc_diag_emit(SC_DIAG_WARNING, nowhere, m);

    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(capture.count, 3u);

    sc_diag_shutdown();
}

static void diag_note_does_not_count(void)
{
    SC_Status status;

    capture_reset();
    status = sc_diag_init(capturing_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    SC_String m = {"n", 1u};
    SC_SourceLocation nowhere = {0u, 0u, 0u};

    sc_diag_emit(SC_DIAG_NOTE, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(capture.count, 1u); /* sink still saw it */
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 0u);

    /* FATAL counts as an error (fatal failure class). */
    sc_diag_emit(SC_DIAG_FATAL, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 0u);

    sc_diag_shutdown();
}

static void diag_shutdown_resets_counters_and_sink(void)
{
    SC_Status status;

    capture_reset();
    status = sc_diag_init(capturing_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    SC_String m = {"x", 1u};
    SC_SourceLocation nowhere = {0u, 0u, 0u};
    sc_diag_emit(SC_DIAG_ERROR, nowhere, m);
    sc_diag_emit(SC_DIAG_WARNING, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 1u);

    sc_diag_shutdown();
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 0u);

    /* After shutdown the default sink is active: no crash, and the
     * counters pick up from zero again. The capturing sink must see
     * nothing, so its record is cleared right before the probe emit. */
    capture_reset();
    sc_diag_emit(SC_DIAG_ERROR, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(capture.count, 0u); /* capturing sink saw nothing */

    sc_diag_shutdown();
}

static void diag_default_sink_path_no_crash(void)
{
    SC_Status status;

    /* Start each default-sink test from pristine counters. */
    sc_diag_shutdown();

    /* init with NULL sink: the default sink is registered. */
    status = sc_diag_init(NULL, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    SC_SourceLocation loc = {2u, 4u, 6u};
    SC_String m = {"default sink message", 20u};

    /* Streams to fd 2; cannot capture stderr portably here, so the
     * contract checked is: no crash and the counters increment. */
    sc_diag_emit(SC_DIAG_ERROR, loc, m);
    sc_diag_emit(SC_DIAG_WARNING, loc, m);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 1u);

    sc_diag_shutdown();
}

static void diag_emit_without_init_uses_default(void)
{
    /* Pristine state: shutdown first (resets counters and sink), then
     * deliberately do NOT init; the capture record is cleared so a
     * stray capture from this test would be observable. */
    sc_diag_shutdown();
    capture_reset();

    SC_SourceLocation nowhere = {0u, 0u, 0u};
    SC_String m = {"before init", 11u};

    /* Emit with no init call: default sink, no crash, counted. */
    sc_diag_emit(SC_DIAG_ERROR, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 0u);
    SC_TEST_ASSERT_EQ_U64(capture.count, 0u); /* capturing sink NOT active */

    sc_diag_shutdown();
}

static void diag_long_message_chunk_fallback(void)
{
    SC_Status status;
    static char long_message[600];
    const size_t message_length = 600u;

    capture_reset();
    status = sc_diag_init(capturing_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    /* A 600-byte static message exceeds the stack scratch and takes
     * the chunked direct-write fallback inside the DEFAULT sink; the
     * capturing sink itself just records it. */
    for (size_t i = 0u; i < message_length; ++i) {
        long_message[i] = (char)('A' + (i % 26u));
    }

    SC_String message = {long_message, message_length};
    SC_SourceLocation loc = {1u, 2u, 3u};

    sc_diag_emit(SC_DIAG_ERROR, loc, message);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);
    SC_TEST_ASSERT_EQ_U64(capture.count, 1u);
    SC_TEST_ASSERT(capture.messages[0].length == message_length);
    SC_TEST_ASSERT(capture.messages[0].data == long_message);

    sc_diag_shutdown();

    /* Now the same long message through the DEFAULT sink: exercises
     * the real chunked write(2) fallback path end to end (crash-free,
     * counter increments; message is a static buffer, no allocation). */
    status = sc_diag_init(NULL, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    sc_diag_emit(SC_DIAG_ERROR, loc, message);
    SC_TEST_ASSERT_EQ_U64(sc_diag_error_count(), 1u);

    sc_diag_shutdown();
}

static void diag_init_replaces_sink(void)
{
    SC_Status status;

    capture_reset();
    status = sc_diag_init(capturing_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    SC_String m = {"first", 5u};
    SC_SourceLocation nowhere = {0u, 0u, 0u};
    sc_diag_emit(SC_DIAG_WARNING, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(capture.count, 1u);

    /* Re-init with NULL: back to the default sink. */
    status = sc_diag_init(NULL, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    sc_diag_emit(SC_DIAG_WARNING, nowhere, m);
    SC_TEST_ASSERT_EQ_U64(capture.count, 1u); /* still one capture */
    SC_TEST_ASSERT_EQ_U64(sc_diag_warning_count(), 2u);

    sc_diag_shutdown();
}

/* ---- table ------------------------------------------------------------ */

const SC_Test sc_diagnostic_test_table[] = {
    {"diagnostic/custom_sink_exact_delivery", diag_custom_sink_receives_exact_delivery},
    {"diagnostic/counting_errors_and_warnings", diag_counting_errors_and_warnings},
    {"diagnostic/note_does_not_count", diag_note_does_not_count},
    {"diagnostic/shutdown_resets", diag_shutdown_resets_counters_and_sink},
    {"diagnostic/default_sink_no_crash", diag_default_sink_path_no_crash},
    {"diagnostic/emit_without_init", diag_emit_without_init_uses_default},
    {"diagnostic/long_message_chunk_fallback", diag_long_message_chunk_fallback},
    {"diagnostic/init_replaces_sink", diag_init_replaces_sink},
};

const size_t sc_diagnostic_test_table_count =
    sizeof sc_diagnostic_test_table / sizeof sc_diagnostic_test_table[0];
