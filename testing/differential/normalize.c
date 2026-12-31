/*
 * testing/differential/normalize.c — -E output normalization
 * (architecture section 11; ctest.h differential contract).
 *
 * GCC and clang write linemarkers (`# <line> "<file>" [flags]`) into
 * -E output; the spaceyc candidate does not (verified against
 * build/spaceyc -E, wave 2). Before any comparison both sides pass
 * through ct_normalize_tokens: linemarker lines are dropped whole
 * (first three bytes '#', ' ', digit), and the remainder is folded
 * into a whitespace-collapsed token stream — one ' ' separator per
 * maximal run of space/tab/CR/LF, no leading or trailing separator.
 * A missing final newline on either side therefore cannot fabricate
 * a mismatch; only non-whitespace byte differences (or a different
 * token count) can.
 *
 * No heap, no stdio, no OS headers: the caller owns the SC_Buffer's
 * arena.
 */

#include "testing/differential/oracle.h"

#include "scstd/base.h"

#include <stddef.h>

/* Whitespace class collapsed by the token fold: space, tab, CR, LF. */
static bool normalize_is_space(unsigned char byte)
{
    return byte == (unsigned char)' ' ||
           byte == (unsigned char)'\t' ||
           byte == (unsigned char)'\r' ||
           byte == (unsigned char)'\n';
}

static bool normalize_is_digit(unsigned char byte)
{
    return byte >= (unsigned char)'0' && byte <= (unsigned char)'9';
}

/*
 * Linemarker rule: the line begins with '#', then one space, then a
 * decimal digit — exactly the shape `# 1 "file.c"` and `# 0
 * "<built-in>"` use. Lines such as "#pragma" or "#line" (no '#'
 * space-digit prefix) are kept: they are preprocessor output, not
 * linemarkers, and the rule stays mechanical.
 */
static bool normalize_is_linemarker(const char *line, size_t length)
{
    return length >= 3u &&
           line[0] == '#' &&
           line[1] == ' ' &&
           normalize_is_digit((unsigned char)line[2]);
}

bool ct_normalize_tokens(const char *in, size_t n, SC_Buffer *out)
{
    bool pending_separator = false;
    bool emitted_any = false;
    size_t i = 0u;

    if (out == NULL || (in == NULL && n != 0u)) {
        return false;
    }

    while (i < n) {
        size_t end = i;

        while (end < n && in[end] != '\n') {
            ++end;
        }

        if (!normalize_is_linemarker(&in[i], end - i)) {
            for (size_t j = i; j < end; ++j) {
                unsigned char byte = (unsigned char)in[j];

                if (normalize_is_space(byte)) {
                    if (emitted_any) {
                        pending_separator = true;
                    }
                    continue;
                }
                if (pending_separator) {
                    if (sc_buffer_append_byte(out, (uint8_t)' ') !=
                        SC_OK) {
                        return false;
                    }
                    pending_separator = false;
                }
                if (sc_buffer_append_byte(out, (uint8_t)byte) != SC_OK) {
                    return false;
                }
                emitted_any = true;
            }
            /* The line's terminating '\n' is a separator candidate; a
             * pending separator is only recorded once content exists,
             * so leading blank lines never emit one. */
            if (end < n && emitted_any) {
                pending_separator = true;
            }
        }
        /* Dropped linemarker lines contribute no separator: their
         * newline separates a dropped line from the next one and the
         * surrounding runs collapse into the single pending one. */

        i = (end < n) ? end + 1u : n;
    }
    return true;
}
