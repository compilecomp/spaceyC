/*
 * testing/fuzz/replay.c — one-input replay through the candidate
 * adapter (wave 4, task W4-T2; fuzz_internal.h documents the
 * classification contract).
 *
 * A recorded generated failure must replay without its generator
 * (architecture section 12): the input bytes plus the compiler
 * configuration reproduce the observation. This file runs exactly one
 * source through the candidate adapter twice (-E, then
 * -fsyntax-only), classifies per the documented table, and renders a
 * bounded message. It never interprets the VERDICT: PASS here means
 * "the candidate honored the fuzz exit contract for this input", not
 * "the candidate is correct"; guilt is decided by the campaign layer
 * comparing against the recorded expectation.
 *
 * No heap, no stdio, no OS headers: the adapter owns its per-call
 * arenas (compiler.h); scratch files go through platform_write_file;
 * messages are rendered into the caller's buffer with local byte
 * helpers only.
 */

#include "testing/fuzz/fuzz_internal.h"

#include "testing/include/compiler.h"
#include "testing/include/platform.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t rp_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool rp_append_span(char *msg, size_t cap, size_t *used,
                           const char *text, size_t len)
{
    size_t i;

    for (i = 0u; i < len; ++i) {
        if (*used + 1u >= cap) {
            msg[*used] = '\0';
            return false;
        }
        msg[(*used)++] = text[i];
    }
    msg[*used] = '\0';
    return true;
}

static bool rp_append_text(char *msg, size_t cap, size_t *used,
                           const char *text)
{
    return rp_append_span(msg, cap, used, text, rp_cstr_len(text));
}

static bool rp_append_u64(char *msg, size_t cap, size_t *used,
                          uint64_t value)
{
    char tmp[20];
    size_t digits = 0u;

    do {
        tmp[digits++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (digits != 0u) {
        if (*used + 1u >= cap) {
            msg[*used] = '\0';
            return false;
        }
        msg[(*used)++] = tmp[--digits];
    }
    msg[*used] = '\0';
    return true;
}

/* Appends an exit code: -1 spells "-1" (the no-status sentinel),
 * never the two's-complement reinterpretation. */
static bool rp_append_exit(char *msg, size_t cap, size_t *used,
                           int code)
{
    if (code < 0) {
        /* two's complement magnitude is <= 64 in practice; spell the
         * sign separately from the magnitude */
        return rp_append_text(msg, cap, used, "-1");
    }
    return rp_append_u64(msg, cap, used, (uint64_t)code);
}

/* ------------------------------------------------------------------ */
/* Public replay                                                       */
/* ------------------------------------------------------------------ */

bool ct_fuzz_replay_once(const char *source, size_t len,
                         const char *scratch_dir,
                         TestStatus *status_out,
                         char *message_out, size_t cap)
{
    static const char file_name[] = "replay_input.c";
    char path[4096];
    size_t dir_len;
    size_t used = 0u;
    Compiler *candidate = NULL;
    CompilerInfo info;
    CompileRequest request;
    CompileResult e_result;
    CompileResult s_result;
    TestStatus status;

    if (status_out != NULL) {
        *status_out = TEST_STATUS_INFRA_ERROR;
    }
    if (message_out != NULL && cap != 0u) {
        message_out[0] = '\0';
    }
    if ((source == NULL && len != 0u) || scratch_dir == NULL ||
        status_out == NULL) {
        return false;
    }

    /* scratch: <scratch_dir>/replay_input.c (created on demand) */
    dir_len = rp_cstr_len(scratch_dir);
    if (dir_len + 1u + sizeof(file_name) > sizeof(path)) {
        return false;
    }
    if (!platform_mkdir_recursive(scratch_dir)) {
        return false;
    }
    {
        size_t i = 0u;

        while (i < dir_len) {
            path[i] = scratch_dir[i];
            ++i;
        }
        if (dir_len == 0u || scratch_dir[dir_len - 1u] != '/') {
            path[i++] = '/';
        }
        {
            size_t j;

            for (j = 0u; file_name[j] != '\0'; ++j) {
                path[i++] = file_name[j];
            }
        }
        path[i] = '\0';
    }
    if (!platform_write_file(path, source, len)) {
        return false;
    }

    candidate = compiler_candidate_create();
    if (candidate == NULL) {
        status = TEST_STATUS_INFRA_ERROR;
        (void)rp_append_text(message_out, cap, &used,
                             "replay infra: candidate adapter "
                             "construction failed");
        *status_out = status;
        return true;
    }
    info = compiler_get_info(candidate);
    if (!info.available) {
        status = TEST_STATUS_INFRA_ERROR;
        (void)rp_append_text(message_out, cap, &used,
                             "replay infra: candidate unavailable: ");
        (void)rp_append_text(message_out, cap, &used,
                             info.unavailable_reason != NULL
                                 ? info.unavailable_reason
                                 : "(no reason recorded)");
        compiler_destroy(candidate);
        *status_out = status;
        return true;
    }

    request.source_path = path;
    request.output_path = NULL;
    request.standard_mode = "c23";
    request.optimization = OPT_O0;
    request.warnings_as_errors = false;
    request.preprocess_only = true; /* -E first */
    request.extra_args = NULL;
    request.extra_count = 0u;
    e_result = compiler_compile(candidate, &request);

    request.preprocess_only = false; /* then -fsyntax-only */
    s_result = compiler_compile(candidate, &request);

    /* Classification (fuzz_internal.h table). A spawn failure is an
     * infrastructure condition (review board W4-R4 F12: the adapter
     * vanished or failed to launch — not a candidate finding). */
    if (e_result.spawn_error != 0 || s_result.spawn_error != 0) {
        status = TEST_STATUS_INFRA_ERROR;
        (void)rp_append_text(message_out, cap, &used,
                             "replay infrastructure: the candidate"
                             " executable failed to spawn");
        compiler_result_destroy(&e_result);
        compiler_result_destroy(&s_result);
        compiler_destroy(candidate);
        *status_out = status;
        return true;
    }
    if (e_result.timed_out || s_result.timed_out) {
        status = TEST_STATUS_TIMEOUT;
        (void)rp_append_text(message_out, cap, &used,
                             "replay timeout: -E ");
        (void)rp_append_text(message_out, cap, &used,
                             e_result.timed_out ? "timed out"
                                                : "ok");
        (void)rp_append_text(message_out, cap, &used,
                             "; -fsyntax-only ");
        (void)rp_append_text(message_out, cap, &used,
                             s_result.timed_out ? "timed out" : "ok");
    } else if (e_result.crashed || s_result.crashed) {
        status = TEST_STATUS_CRASH;
        (void)rp_append_text(message_out, cap, &used,
                             "replay crash: -E ");
        (void)rp_append_text(message_out, cap, &used,
                             e_result.crashed ? "crashed" : "ok");
        (void)rp_append_text(message_out, cap, &used,
                             "; -fsyntax-only ");
        (void)rp_append_text(message_out, cap, &used,
                             s_result.crashed ? "crashed" : "ok");
    } else {
        int e_code = e_result.exit_code;
        int s_code = s_result.exit_code;
        bool e_bad = e_code < 0 || e_code > 2;
        bool s_bad = s_code < 0 || s_code > 2;

        /*
         * Review board W4-R4 F12: negative exit codes printed as
         * (uint64_t)(-1) = 18446744073709551615; the adapters use -1
         * as "no exit status", spelled as such here.
         */
        if (e_bad || s_bad) {
            status = TEST_STATUS_FAIL;
            (void)rp_append_text(message_out, cap, &used,
                                 "replay exit contract violated: "
                                 "-E exit ");
            (void)rp_append_exit(message_out, cap, &used, e_code);
            (void)rp_append_text(message_out, cap, &used,
                                 "; -fsyntax-only exit ");
            (void)rp_append_exit(message_out, cap, &used, s_code);
        } else {
            status = TEST_STATUS_PASS;
            (void)rp_append_text(message_out, cap, &used,
                                 "replay ok: -E exit ");
            (void)rp_append_exit(message_out, cap, &used, e_code);
            (void)rp_append_text(message_out, cap, &used,
                                 "; -fsyntax-only exit ");
            (void)rp_append_exit(message_out, cap, &used, s_code);
        }
    }

    compiler_result_destroy(&e_result);
    compiler_result_destroy(&s_result);
    compiler_destroy(candidate);
    *status_out = status;
    return true;
}
