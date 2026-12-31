/*
 * testing/reduction/reducer.c — the public reduce_testcase driver
 * (architecture section 13; the frozen contract is result_store.h).
 *
 * Line-oriented delta debugging followed by a character-level pass,
 * iterated to fixed point within max_passes (0 selects the default
 * 32; the fuzzer driver's timeout policy owns this bound). The input
 * file is NEVER modified: it is read once, the reduction runs on
 * in-memory copies, and the best candidate is written to output_path
 * at the end (a byte copy of the original when nothing reduced).
 *
 * A reduction log APPENDS to output_path + ".log": one header line,
 * one line per tried chunk (stage, line index, byte range, accept or
 * reject with the resulting size), and one footer, so every predicate
 * decision is auditable. Log failures demote to silent operation: the
 * reduction result itself stays authoritative.
 *
 * Ownership: the frozen signature has no arena parameter, so — like
 * the compile and process layers — each call owns ONE internal
 * per-call arena set (three small scstd arenas inside a stack
 * ReduceWork; see reduction_internal.h). Nothing escapes the call;
 * the input and output cross the boundary only through the platform
 * file API.
 */

#include "testing/reduction/reduction_internal.h"

#include "scstd/base.h"
#include "scstd/memory.h"
#include "testing/include/platform.h"

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Small text helpers (no <string.h>: -Iscstd shadows it)              */
/* ------------------------------------------------------------------ */

static size_t reducer_cstr_len(const char *s)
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

/* ------------------------------------------------------------------ */
/* Chunked-current helpers                                             */
/* ------------------------------------------------------------------ */

void reduce_copy_span(const SC_Buffer *buffer, size_t offset,
                      size_t length, char *dst)
{
    const SC_BufferChunk *chunk;
    size_t base = 0u;
    size_t done = 0u;

    if (buffer == NULL || dst == NULL || length == 0u) {
        return;
    }
    chunk = buffer->first;
    while (chunk != NULL && done < length) {
        size_t chunk_end = base + chunk->used;

        if (offset < chunk_end && base < offset + length) {
            size_t from = (offset > base) ? offset - base : 0u;
            size_t span_end = (offset + length < chunk_end)
                                  ? offset + length - base
                                  : chunk->used;
            size_t piece = span_end - from;

            if (piece > length - done) {
                piece = length - done;
            }
            (void)sc_memcpy(dst + done, chunk->data + from, piece);
            done += piece;
        }
        base += chunk->used;
        chunk = chunk->next;
    }
}

/* ------------------------------------------------------------------ */
/* Line-start table                                                    */
/* ------------------------------------------------------------------ */

/* Counts '\n' bytes in the chunked current buffer. */
static size_t reducer_count_newlines(const SC_Buffer *buffer)
{
    const SC_BufferChunk *chunk = buffer->first;
    size_t newlines = 0u;

    while (chunk != NULL) {
        for (size_t i = 0u; i < chunk->used; ++i) {
            if (chunk->data[i] == (unsigned char)'\n') {
                ++newlines;
            }
        }
        chunk = chunk->next;
    }
    return newlines;
}

const size_t *reduce_line_starts(ReduceWork *work, size_t *count_out)
{
    size_t total = work->current.length;
    size_t newlines = reducer_count_newlines(&work->current);
    unsigned char last_byte = 0u;
    size_t count;
    size_t *starts;
    const SC_BufferChunk *chunk;
    size_t index;
    size_t position;

    if (count_out == NULL) {
        return NULL;
    }
    *count_out = 0u;

    /*
     * Lines are the '\n'-terminated spans; a final unterminated line
     * counts as one line. "" has no lines; "\n" has one (empty) line;
     * "a\n" has exactly one line (no empty tail line).
     */
    if (total != 0u) {
        char sink;

        reduce_copy_span(&work->current, total - 1u, 1u, &sink);
        last_byte = (unsigned char)sink;
    }
    count = newlines +
            ((total != 0u && last_byte != (unsigned char)'\n') ? 1u : 0u);
    *count_out = count;
    if (count == 0u) {
        return NULL;
    }

    sc_arena_reset(&work->lines);
    starts = (size_t *)sc_arena_alloc(&work->lines,
                                      count * sizeof(size_t), 8u);
    if (starts == NULL) {
        *count_out = 0u;
        return NULL;
    }

    /* Line starts: 0, plus (p + 1) for every '\n' at p that is not
     * the final byte (a trailing '\n' opens no new line). */
    index = 0u;
    position = 0u;
    starts[index++] = 0u;
    chunk = work->current.first;
    while (chunk != NULL) {
        for (size_t i = 0u; i < chunk->used; ++i) {
            if (chunk->data[i] == (unsigned char)'\n' &&
                position + 1u < total) {
                starts[index++] = position + 1u;
            }
            ++position;
        }
        chunk = chunk->next;
    }
    return starts;
}

/* ------------------------------------------------------------------ */
/* Reduction log                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char data[160];
    size_t used;
} LogLine;

static void log_append_str(LogLine *line, const char *text)
{
    while (*text != '\0' && line->used + 1u < sizeof(line->data)) {
        line->data[line->used++] = *text++;
    }
}

static void log_append_u64(LogLine *line, uint64_t value)
{
    char digits[20];
    size_t count = 0u;

    do {
        digits[count++] = (char)('0' + (char)(value % 10u));
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));
    while (count != 0u && line->used + 1u < sizeof(line->data)) {
        line->data[line->used++] = digits[--count];
    }
}

static void log_flush(ReduceWork *work, const LogLine *line)
{
    if (work->log_ok && work->log_path != NULL) {
        work->log_ok = platform_append_file(work->log_path, line->data,
                                            line->used);
    }
}

/* ------------------------------------------------------------------ */
/* Trial deletion + predicate verification                             */
/* ------------------------------------------------------------------ */

bool reduce_try_delete(ReduceWork *work, size_t start, size_t end,
                       const char *what, size_t line_index)
{
    SC_ArenaMark mark;
    char *candidate;
    const char *candidate_ptr;
    size_t total;
    size_t new_length;
    bool accepted;
    LogLine entry;

    if (work == NULL || work->predicate == NULL ||
        work->predicate->accept == NULL || start >= end ||
        end > work->current.length) {
        return false;
    }

    total = work->current.length;
    new_length = total - (end - start);

    /* One contiguous trial block per try; the mark makes every try
     * free, accepted or rejected. */
    mark = sc_arena_mark(&work->trial);
    candidate = (char *)sc_arena_alloc(
        &work->trial, (new_length != 0u) ? new_length : 1u, 1u);
    if (candidate == NULL) {
        (void)sc_arena_rewind(&work->trial, mark);
        return false;
    }

    reduce_copy_span(&work->current, 0u, start, candidate);
    reduce_copy_span(&work->current, end, total - end,
                     candidate + start);

    /* Empty candidates still receive a valid (stable) pointer. */
    candidate_ptr = (new_length != 0u) ? candidate : &work->empty_byte;
    work->predicate_calls += 1u;
    accepted = work->predicate->accept(candidate_ptr, new_length,
                                       work->predicate->context);

    if (accepted) {
        /* Commit before the rewind frees the trial block. */
        sc_buffer_reset(&work->current);
        if (new_length != 0u &&
            sc_buffer_append(&work->current, candidate, new_length) !=
                SC_OK) {
            /* Keep-arena exhaustion: refuse this reduction and keep
             * the previous bytes (never a partial candidate). */
            (void)sc_arena_rewind(&work->trial, mark);
            return false;
        }
        work->accepted_count += 1u;
    }
    (void)sc_arena_rewind(&work->trial, mark);

    entry.used = 0u;
    log_append_str(&entry, "try ");
    log_append_str(&entry, what);
    log_append_str(&entry, " ");
    log_append_u64(&entry, (uint64_t)line_index);
    log_append_str(&entry, " bytes ");
    log_append_u64(&entry, (uint64_t)start);
    log_append_str(&entry, "..");
    log_append_u64(&entry, (uint64_t)end);
    log_append_str(&entry, (accepted ? ": accept (" : ": reject ("));
    log_append_u64(&entry, (uint64_t)(accepted ? new_length : total));
    log_append_str(&entry, " bytes)\n");
    log_flush(work, &entry);
    return accepted;
}

/* ------------------------------------------------------------------ */
/* Public driver (result_store.h)                                      */
/* ------------------------------------------------------------------ */

static bool reducer_work_init(ReduceWork *work)
{
    work->predicate = NULL;
    work->log_path = NULL;
    work->log_ok = true;
    work->empty_byte = '\0';
    work->predicate_calls = 0u;
    work->accepted_count = 0u;

    if (sc_arena_init(&work->keep, REDUCE_ARENA_INITIAL_HINT,
                      REDUCE_ARENA_RETENTION_HINT) != SC_OK) {
        return false;
    }
    if (sc_arena_init(&work->trial, REDUCE_ARENA_INITIAL_HINT,
                      REDUCE_ARENA_RETENTION_HINT) != SC_OK) {
        sc_arena_destroy(&work->keep);
        return false;
    }
    if (sc_arena_init(&work->lines, REDUCE_ARENA_INITIAL_HINT,
                      REDUCE_ARENA_RETENTION_HINT) != SC_OK) {
        sc_arena_destroy(&work->trial);
        sc_arena_destroy(&work->keep);
        return false;
    }
    if (sc_buffer_init(&work->current, &work->keep, 0u) != SC_OK) {
        sc_arena_destroy(&work->lines);
        sc_arena_destroy(&work->trial);
        sc_arena_destroy(&work->keep);
        return false;
    }
    return true;
}

static void reducer_work_destroy(ReduceWork *work)
{
    sc_arena_destroy(&work->lines);
    sc_arena_destroy(&work->trial);
    sc_arena_destroy(&work->keep);
}

bool reduce_testcase(const char *input_path, const char *output_path,
                     const ReductionPredicate *predicate,
                     uint32_t max_passes)
{
    ReduceWork work;
    char *data = NULL;
    size_t size = 0u;
    size_t log_len;
    char *log_path;
    uint32_t passes;
    bool any_reduced = false;
    bool written = false;
    size_t original_size;
    LogLine header;
    LogLine footer;

    if (input_path == NULL || output_path == NULL || predicate == NULL ||
        predicate->accept == NULL) {
        return false;
    }
    if (!reducer_work_init(&work)) {
        return false;
    }
    work.predicate = predicate;

    /* The input file is read ONCE and never written by the reducer. */
    if (!platform_read_file(input_path, &data, &size)) {
        reducer_work_destroy(&work);
        return false;
    }
    /*
     * platform_read_file results are borrowed from the platform
     * layer's internal read arena (the frozen platform.h has no
     * destroy function; the current resolution documents that
     * results accumulate there for the harness lifetime and callers
     * copy when they must keep data). The reducer copies into its
     * per-call arena immediately; the borrowed window is dead after
     * this block.
     */
    if (size != 0u &&
        sc_buffer_append(&work.current, data, size) != SC_OK) {
        reducer_work_destroy(&work);
        return false;
    }
    data = NULL;

    /* Log path: output_path + ".log" (kept in the per-call arena). */
    log_len = reducer_cstr_len(output_path);
    log_path = (char *)sc_arena_alloc(&work.keep, log_len + 5u, 1u);
    if (log_path == NULL) {
        reducer_work_destroy(&work);
        return false;
    }
    for (size_t i = 0u; i < log_len; ++i) {
        log_path[i] = output_path[i];
    }
    log_path[log_len + 0u] = '.';
    log_path[log_len + 1u] = 'l';
    log_path[log_len + 2u] = 'o';
    log_path[log_len + 3u] = 'g';
    log_path[log_len + 4u] = '\0';
    work.log_path = log_path;

    original_size = work.current.length;
    passes = (max_passes == 0u) ? REDUCE_DEFAULT_PASSES : max_passes;

    header.used = 0u;
    log_append_str(&header, "reduce input ");
    log_append_str(&header, input_path);
    log_append_str(&header, " (");
    log_append_u64(&header, (uint64_t)original_size);
    log_append_str(&header, " bytes), max passes ");
    log_append_u64(&header, (uint64_t)passes);
    log_append_str(&header, "\n");
    log_flush(&work, &header);

    /*
     * Iterate (line ddmin, then character ddmin) rounds to fixed
     * point within the pass bound; each kernel verifies the predicate
     * after every accepted reduction (reduce_try_delete).
     */
    for (uint32_t pass = 0u; pass < passes; ++pass) {
        size_t line_accepts = minimize_lines(&work);
        size_t char_accepts = minimize_characters(&work);

        if (line_accepts == 0u && char_accepts == 0u) {
            break;
        }
        any_reduced = true;
    }

    /* Write the best candidate (a copy of the original when nothing
     * reduced); platform_write_file is atomic (temp + rename). */
    {
        size_t final_size = work.current.length;
        char *flat = (char *)sc_arena_alloc(
            &work.keep, (final_size != 0u) ? final_size : 1u, 1u);

        if (flat != NULL) {
            reduce_copy_span(&work.current, 0u, final_size, flat);
            written = platform_write_file(output_path, flat, final_size);
        }
    }

    footer.used = 0u;
    log_append_str(&footer, "done ");
    log_append_u64(&footer, (uint64_t)work.current.length);
    log_append_str(&footer, " bytes (from ");
    log_append_u64(&footer, (uint64_t)original_size);
    log_append_str(&footer, "), accepts ");
    log_append_u64(&footer, (uint64_t)work.accepted_count);
    log_append_str(&footer, ", predicate calls ");
    log_append_u64(&footer, (uint64_t)work.predicate_calls);
    log_append_str(&footer, any_reduced ? ", reduced\n"
                                        : ", not reduced\n");
    log_flush(&work, &footer);

    reducer_work_destroy(&work);
    return any_reduced && written;
}
