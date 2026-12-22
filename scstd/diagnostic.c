/*
 * Diagnostic module (design section 4.10).
 *
 * Diagnostics are formatted and streamed immediately to the current
 * sink; no unbounded diagnostic list is accumulated anywhere. Only
 * the bounded counters (errors, warnings) outlive a call.
 *
 * The default sink writes the fully formatted line to file
 * descriptor 2 through write(2) with partial-write and EINTR
 * handling. The formatter uses a bounded stack scratch buffer and
 * falls back to chunked direct writes when a message does not fit:
 * prefix through the scratch buffer, message in bounded chunks, then
 * the trailing newline. No byte of the message is ever dropped and
 * nothing is allocated, so the diagnostic path cannot itself fail
 * for resource reasons.
 *
 * Single-instance module: the sink configuration is one module-static
 * record guarded by an initialized flag. sc_diag_init(NULL, user)
 * selects the default sink; sc_diag_shutdown restores the pristine
 * default state (default sink, NULL user, zero counters).
 *
 * No stdio, no malloc, no diagnostic-count ceiling.
 */

#include "diagnostic.h"

#include <errno.h>
#include <stddef.h>
#include <unistd.h> /* write(2) */

/* fd 2 is the standard error sink required by design section 4.10. */
#define SC_DIAG_STDERR_FD 2

/*
 * Bounded stack scratch for one formatted line: "file:<id> line:<l>
 * col:<c> <kind>: ". 64 bytes cover the longest possible prefix
 * (three 20-digit numbers plus tag text) with room to spare.
 */
#define SC_DIAG_SCRATCH_SIZE 64u

/* Chunk size for the no-fit fallback path (design: chunked writes). */
#define SC_DIAG_CHUNK_SIZE 128u

/* file_id 0 means "no location": the location line is omitted. */
#define SC_DIAG_NO_FILE_ID 0u

static const char *const sc_diag_kind_text[4] = {
    "note", "warning", "error", "fatal"
};

/*
 * Module state (single instance, documented in the header comment):
 * sink, user pointer, initialized flag, and the two bounded
 * counters. The pristine state uses the default sink, so an emit
 * before any sc_diag_init call is well-defined.
 */
static struct {
    SC_DiagSinkFn sink;
    void *user;
    bool initialized;
    uint32_t error_count;
    uint32_t warning_count;
} sc_diag_state = {
    sc_diag_default_sink, NULL, false, 0u, 0u};

/* ---- raw output (write(2) loop with EINTR and partial writes) ---- */

static void sc_diag_write_all(const char *data, size_t size)
{
    const char *cursor = data;

    while (size > 0u) {
        ssize_t written = write(SC_DIAG_STDERR_FD, cursor, size);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return; /* reporting must not abort the compiler */
        }
        if (written == 0) {
            return;
        }
        cursor += (size_t)written;
        size -= (size_t)written;
    }
}

/* Bounded decimal formatter into scratch; returns digits written. */
static size_t sc_diag_u32_to_dec(uint32_t value, char *dst)
{
    char tmp[10]; /* max uint32_t is 10 decimal digits */
    size_t count = 0u;

    do {
        tmp[count] = (char)('0' + (int)(value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u);

    for (size_t i = 0u; i < count; ++i) {
        dst[i] = tmp[count - 1u - i];
    }
    return count;
}

/* Appends a literal onto scratch; returns false when it would overflow.
 * The length is compared BEFORE subtracting so the subtraction cannot
 * wrap for lengths larger than the scratch size. */
static bool sc_diag_scratch_copy(char *scratch, size_t *used,
                                 const char *text, size_t text_len)
{
    if (text_len > SC_DIAG_SCRATCH_SIZE - *used) {
        return false;
    }
    for (size_t i = 0u; i < text_len; ++i) {
        scratch[*used + i] = text[i];
    }
    *used += text_len;
    return true;
}

/* Appends a decimal number onto scratch; false on overflow. */
static bool sc_diag_scratch_u32(char *scratch, size_t *used, uint32_t value)
{
    char digits[10];
    size_t count = sc_diag_u32_to_dec(value, digits);

    if (*used > SC_DIAG_SCRATCH_SIZE - count) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        scratch[*used + i] = digits[i];
    }
    *used += count;
    return true;
}

void sc_diag_default_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    char scratch[SC_DIAG_SCRATCH_SIZE];
    size_t used = 0u;
    bool fits = true;

    (void)user;

    if ((unsigned)kind > 3u) {
        kind = SC_DIAG_NOTE; /* unknown kinds degrade, never crash */
    }

    /* Location prefix when a source file is identified. */
    if (location.file_id != SC_DIAG_NO_FILE_ID) {
        fits &= sc_diag_scratch_copy(scratch, &used, "file:", 5u);
        fits &= sc_diag_scratch_u32(scratch, &used, location.file_id);
        fits &= sc_diag_scratch_copy(scratch, &used, " line:", 6u);
        fits &= sc_diag_scratch_u32(scratch, &used, location.line);
        fits &= sc_diag_scratch_copy(scratch, &used, " col:", 5u);
        fits &= sc_diag_scratch_u32(scratch, &used, location.column);
        fits &= sc_diag_scratch_copy(scratch, &used, " ", 1u);
    }

    /* "<kind>: " completes the prefix. */
    {
        const char *kind_text = sc_diag_kind_text[kind];
        size_t kind_len = 0u;

        while (kind_text[kind_len] != '\0') {
            ++kind_len;
        }
        fits &= sc_diag_scratch_copy(scratch, &used, kind_text, kind_len);
        fits &= sc_diag_scratch_copy(scratch, &used, ": ", 2u);
    }

    /*
     * Fast path: the whole line fits into scratch. The scratch
     * buffer is the design's reusable bounded buffer; message is
     * never copied out of caller storage when it fits plus newline.
     * The comparison is ordered so the subtraction cannot wrap even
     * if a prefix append ended exactly at the buffer size.
     */
    if (fits && used + 1u <= SC_DIAG_SCRATCH_SIZE &&
        message.length <= SC_DIAG_SCRATCH_SIZE - used - 1u) {
        for (size_t i = 0u; i < message.length; ++i) {
            scratch[used + i] = message.data[i];
        }
        used += message.length;
        scratch[used] = '\n';
        ++used;
        sc_diag_write_all(scratch, used);
        return;
    }

    /*
     * Fallback (design 4.10): bounded chunked/direct writes. The
     * prefix goes out first, the message in SC_DIAG_CHUNK_SIZE
     * pieces, the newline last. No truncation, no allocation.
     */
    sc_diag_write_all(scratch, used);

    if (message.length > 0u && message.data != NULL) {
        size_t offset = 0u;
        while (offset < message.length) {
            size_t take = message.length - offset;
            if (take > SC_DIAG_CHUNK_SIZE) {
                take = SC_DIAG_CHUNK_SIZE;
            }
            sc_diag_write_all(message.data + offset, take);
            offset += take;
        }
    }

    sc_diag_write_all("\n", 1u);
}

SC_Status sc_diag_init(SC_DiagSinkFn sink, void *user)
{
    if (sink == NULL) {
        sc_diag_state.sink = sc_diag_default_sink;
    } else {
        sc_diag_state.sink = sink;
    }
    sc_diag_state.user = user;
    sc_diag_state.initialized = true;
    /* Counters survive re-init by design: they are compilation
     * totals, not sink-session totals; sc_diag_shutdown clears them. */
    return SC_OK;
}

void sc_diag_emit(SC_DiagnosticKind kind, SC_SourceLocation location,
                  SC_String message)
{
    if (sc_diag_state.sink == NULL) {
        /* Defensive: an explicit NULL sink function is refused at
         * init, but a state corrupted to NULL still must not crash. */
        sc_diag_state.sink = sc_diag_default_sink;
    }

    sc_diag_state.sink(kind, location, message, sc_diag_state.user);

    switch (kind) {
    case SC_DIAG_WARNING:
        ++sc_diag_state.warning_count;
        break;
    case SC_DIAG_ERROR:
    case SC_DIAG_FATAL:
        ++sc_diag_state.error_count;
        break;
    case SC_DIAG_NOTE:
    default:
        break; /* notes never change the counters */
    }
}

uint32_t sc_diag_error_count(void)
{
    return sc_diag_state.error_count;
}

uint32_t sc_diag_warning_count(void)
{
    return sc_diag_state.warning_count;
}

void sc_diag_shutdown(void)
{
    sc_diag_state.sink = sc_diag_default_sink;
    sc_diag_state.user = NULL;
    sc_diag_state.initialized = false;
    sc_diag_state.error_count = 0u;
    sc_diag_state.warning_count = 0u;
}
