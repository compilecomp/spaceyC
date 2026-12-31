/*
 * testing/storage/jsonl.c — the centralized JSON text writers
 * (c23-compiler-testing-architecture.md sections 13, 14;
 * testing/include/result_store.h).
 *
 * Every JSON string this harness writes escapes through
 * ct_json_escape exactly once:
 *
 *   '"'  ->  \"        '\\'  ->  \\
 *   bytes 0x00-0x1F  ->  \u00xx  (lowercase hex, e.g. \u000a)
 *   every other byte  ->  verbatim (UTF-8 passes through unchanged)
 *
 * The escaper appends the escaped CONTENT only; the serializers add
 * the surrounding quotes, so an empty string stays "". A NULL string
 * never reaches the escaper: serializers map NULL fields to the JSON
 * literal null (result_store.h: failure_id and skip_reason are null
 * when absent). Input is NUL terminated C text; an embedded NUL ends
 * the string because a JSON string field is text, never binary.
 *
 * Record layouts (single line, trailing '\n', field order frozen by
 * result_store.h):
 *
 *   run record:
 *     {"run_id":..,"job_id":..,"test_id":..,"compiler":..,
 *      "optimization":..,"status":..,"compiler_exit_code":..,
 *      "program_exit_code":..,"duration_ms":..,"failure_id":..,
 *      "skip_reason":..}
 *
 *   failure record:
 *     {"failure_id":..,"test_id":..,"classification":..,
 *      "compiler":..,"optimization":..,"observed":..,
 *      "confirmed":..,"minimized":..,"generator":..,"seed":..,
 *      "reason":..}
 *
 * "observed" carries the observed TestStatus name; "reason" carries
 * the FailureRecord.skip_like_reason summary; "generator" is "" for
 * curated tests (empty string, per the struct contract, not null).
 * failure.json is the same single-line object plus the newline, so
 * the failure store can regenerate and rewrite it byte identically.
 *
 * No heap, no stdio, no OS headers; output accumulates in the
 * caller's SC_Buffer (arena owned). <string.h> is not included
 * because -Iscstd shadows it; byte helpers are local.
 */

#include "testing/include/result_store.h"

#include "scstd/buffer.h"

#include <stddef.h>
#include <stdint.h>

bool ct_json_escape(SC_Buffer *buffer, const char *text);
bool ct_jsonl_run_record(const RunRecord *record, SC_Buffer *buffer);
bool ct_jsonl_failure_record(const FailureRecord *record,
                             SC_Buffer *buffer);

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t json_cstr_len(const char *s)
{
    size_t len = 0u;

    if (s == NULL) {
        return 0u;
    }
    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool json_append(SC_Buffer *buffer, const void *data, size_t size)
{
    return sc_buffer_append(buffer, data, size) == SC_OK;
}

static bool json_append_lit(SC_Buffer *buffer, const char *text)
{
    return json_append(buffer, text, json_cstr_len(text));
}

/* Lowercase hex digit for values 0..15. */
static char json_hex_digit(unsigned value)
{
    return (char)(value < 10u ? '0' + value : 'a' + (value - 10u));
}

static bool json_append_u64(SC_Buffer *buffer, uint64_t value)
{
    char digits[20];
    size_t count = 0u;

    do {
        digits[count] = (char)('0' + (value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));

    while (count != 0u) {
        if (!json_append(buffer, &digits[count - 1u], 1u)) {
            return false;
        }
        --count;
    }
    return true;
}

static bool json_append_i64(SC_Buffer *buffer, int64_t value)
{
    uint64_t magnitude;

    if (value < 0) {
        if (!json_append(buffer, "-", 1u)) {
            return false;
        }
        magnitude = (uint64_t)(-(value + 1)) + 1u; /* INT64_MIN safe */
    } else {
        magnitude = (uint64_t)value;
    }
    return json_append_u64(buffer, magnitude);
}

/* "value" for a string, "null" for NULL. */
static bool json_string_or_null(SC_Buffer *buffer, const char *text)
{
    if (text == NULL) {
        return json_append_lit(buffer, "null");
    }
    if (!json_append(buffer, "\"", 1u)) {
        return false;
    }
    if (!ct_json_escape(buffer, text)) {
        return false;
    }
    return json_append(buffer, "\"", 1u);
}

/* ------------------------------------------------------------------ */
/* Escaper                                                             */
/* ------------------------------------------------------------------ */

bool ct_json_escape(SC_Buffer *buffer, const char *text)
{
    size_t len;
    size_t run = 0u;
    size_t i;

    if (buffer == NULL || text == NULL) {
        return false; /* NULL fields are the serializers' null case */
    }
    len = json_cstr_len(text);
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)text[i];

        if (c == (unsigned char)'"' || c == (unsigned char)'\\' ||
            c < 0x20u) {
            if (run != 0u && !json_append(buffer, text + i - run, run)) {
                return false;
            }
            run = 0u;
            if (c == (unsigned char)'"') {
                if (!json_append_lit(buffer, "\\\"")) {
                    return false;
                }
            } else if (c == (unsigned char)'\\') {
                if (!json_append_lit(buffer, "\\\\")) {
                    return false;
                }
            } else {
                char escape[6];

                escape[0] = '\\';
                escape[1] = 'u';
                escape[2] = '0';
                escape[3] = '0';
                escape[4] = json_hex_digit(((unsigned)c >> 4u) & 0x0fu);
                escape[5] = json_hex_digit((unsigned)c & 0x0fu);
                if (!json_append(buffer, escape, sizeof(escape))) {
                    return false;
                }
            }
        } else {
            ++run;
        }
    }
    if (run != 0u && !json_append(buffer, text + len - run, run)) {
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Run record                                                          */
/* ------------------------------------------------------------------ */

bool ct_jsonl_run_record(const RunRecord *record, SC_Buffer *buffer)
{
    const TestResult *r;

    if (record == NULL || buffer == NULL) {
        return false;
    }
    r = &record->result;
    if (!json_append_lit(buffer, "{\"run_id\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, record->run_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"job_id\":") ||
        !json_append_u64(buffer, record->job_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"test_id\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, r->test_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"compiler\":\"") ||
        !json_append_lit(buffer, compiler_kind_name(r->compiler)) ||
        !json_append_lit(buffer, "\",\"optimization\":\"") ||
        !json_append_lit(buffer, optimization_level_name(r->optimization)) ||
        !json_append_lit(buffer, "\",\"status\":\"") ||
        !json_append_lit(buffer, test_status_name(r->status)) ||
        !json_append_lit(buffer, "\",\"compiler_exit_code\":") ||
        !json_append_i64(buffer, r->compiler_exit_code) ||
        !json_append_lit(buffer, ",\"program_exit_code\":") ||
        !json_append_i64(buffer, r->program_exit_code) ||
        !json_append_lit(buffer, ",\"duration_ms\":") ||
        !json_append_u64(buffer, r->duration_ms) ||
        !json_append_lit(buffer, ",\"failure_id\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, r->failure_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"skip_reason\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, r->skip_reason)) {
        return false;
    }
    return json_append_lit(buffer, "}\n");
}

/* ------------------------------------------------------------------ */
/* Failure record                                                      */
/* ------------------------------------------------------------------ */

bool ct_jsonl_failure_record(const FailureRecord *record,
                             SC_Buffer *buffer)
{
    if (record == NULL || buffer == NULL) {
        return false;
    }
    if (!json_append_lit(buffer, "{\"failure_id\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, record->failure_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"test_id\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, record->test_id)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"classification\":\"") ||
        !json_append_lit(buffer, failure_class_name(record->classification)) ||
        !json_append_lit(buffer, "\",\"compiler\":\"") ||
        !json_append_lit(buffer, compiler_kind_name(record->compiler)) ||
        !json_append_lit(buffer, "\",\"optimization\":\"") ||
        !json_append_lit(buffer,
                         optimization_level_name(record->optimization)) ||
        !json_append_lit(buffer, "\",\"observed\":\"") ||
        !json_append_lit(buffer, test_status_name(record->observed)) ||
        !json_append_lit(buffer, "\",\"confirmed\":") ||
        !json_append_lit(buffer,
                         record->confirmed ? "true" : "false") ||
        !json_append_lit(buffer, ",\"minimized\":") ||
        !json_append_lit(buffer,
                         record->minimized ? "true" : "false") ||
        !json_append_lit(buffer, ",\"generator\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, record->generator)) {
        return false;
    }
    if (!json_append_lit(buffer, ",\"seed\":") ||
        !json_append_u64(buffer, record->seed) ||
        !json_append_lit(buffer, ",\"reason\":")) {
        return false;
    }
    if (!json_string_or_null(buffer, record->skip_like_reason)) {
        return false;
    }
    return json_append_lit(buffer, "}\n");
}
