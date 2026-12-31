/*
 * testing/differential/normalize.c — -E output normalization
 * (architecture section 11; ctest.h differential contract).
 *
 * GCC and clang write linemarkers (`# <line> "<file>" [flags]`) into
 * -E output; the spaceyc candidate does not (verified against
 * build/spaceyc -E, wave 2). Before any comparison both sides pass
 * through ct_normalize_tokens, which produces a CANONICAL TOKEN
 * STREAM: each preprocessing token is appended as its exact bytes
 * followed by one '\n' separator. Two -E outputs represent the same
 * token sequence exactly when their canonical streams are equal.
 *
 * Why a tokenizer and not whitespace collapsing (the wave 4
 * integration finding): the candidate's -E writer emits one space
 * after every token ("int ( * p )"), while GCC emits whitespace only
 * where token boundaries require it ("int (*p)"). Collapsing runs to
 * a single space still leaves "( *" different from "(*", so the two
 * forms of the SAME token sequence compared unequal. Stripping all
 * whitespace instead would MERGE genuinely different sequences
 * ("a + + b" and "a ++ b" both become "a++b"), because GCC inserts
 * separating whitespace only where needed. The tokenizer resolves
 * both: punctuation self-delimits, identifiers and pp-numbers run to
 * their maximal extent, and string and character literals scan to
 * their closing quote, so adjacency never fabricates or destroys a
 * boundary.
 *
 * Token rules implemented (C23 6.4 pp-tokens, -E output population):
 *   - whitespace (space, tab, CR, LF, and the vertical group)
 *     separates and is dropped;
 *   - a linemarker line ('#', ' ', digit, ...) is dropped whole
 *     before tokenization (GCC `# 1 "file"` / `# 0 "<built-in>"`);
 *   - identifier-continuation bytes ([A-Za-z0-9_]) plus any byte
 *     with the high bit set (UTF-8 text) form one identifier token;
 *   - pp-numbers are maximal runs of [A-Za-z0-9_.] extended by a
 *     '+' or '-' sign only after an exponent marker e E p P, and
 *     CONTINUE over C23 digit separators (1'506 is ONE token; the
 *     wave 4 fuzz campaign found the split when the array-bounds
 *     template put separators in every bound);
 *   - string and character literals (optionally prefixed by u8, u,
 *     U, L, or a letter run directly attached to the quote) scan to
 *     the unescaped closing quote of their kind; an unterminated
 *     literal consumes the rest of the line (a diagnostic side,
 *     never silently truncated mid-stream);
 *   - every other byte starts a punctuator: the longest matching
 *     entry of the C punctuator table below. Unknown bytes are
 *     single-token bytes (the -E population contains no such byte
 *     in valid output; a stray byte compares as itself).
 *
 * No heap, no stdio, no OS headers: the caller owns the SC_Buffer's
 * arena. A buffer append failure aborts with false.
 */

#include "testing/differential/oracle.h"

#include "scstd/buffer.h"

#include <stddef.h>
#include <stdint.h>

/* Whitespace class separating pp-tokens (C23 6.4 plus CR). */
static bool normalize_is_space(unsigned char byte)
{
    return byte == (unsigned char)' ' ||
           byte == (unsigned char)'\t' ||
           byte == (unsigned char)'\r' ||
           byte == (unsigned char)'\n' ||
           byte == (unsigned char)'\v' ||
           byte == (unsigned char)'\f';
}

static bool normalize_is_digit(unsigned char byte)
{
    return byte >= (unsigned char)'0' && byte <= (unsigned char)'9';
}

static bool normalize_is_ident_byte(unsigned char byte)
{
    return (byte >= (unsigned char)'a' && byte <= (unsigned char)'z') ||
           (byte >= (unsigned char)'A' && byte <= (unsigned char)'Z') ||
           normalize_is_digit(byte) || byte == (unsigned char)'_' ||
           byte >= 0x80u; /* UTF-8 continuation and text bytes */
}

/*
 * Linemarker rule: the line begins with '#', then one space, then a
 * decimal digit — exactly the shape `# 1 "file.c"` and `# 0
 * "<built-in>"` use. Lines such as "#pragma" or "#line" (no
 * '#'-space-digit prefix) are kept: they are preprocessor output,
 * not linemarkers, and the rule stays mechanical.
 */
static bool normalize_is_linemarker(const char *line, size_t length)
{
    return length >= 3u &&
           line[0] == '#' &&
           line[1] == ' ' &&
           normalize_is_digit((unsigned char)line[2]);
}

/*
 * Punctuator table. Longest-match over this list reproduces the C23
 * punctuator set; the digraph spellings are included because -E
 * output keeps the digraphs (the wave 1 lexer records them and the
 * -E writer spells them back).
 */
static const char *const normalize_punctuators[] = {
    "%:%:", "<<=", ">>=", "...",
    "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
    "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "#", "##",
    "<:", ":>", "<%", "%>", "%:", ";", "{", "}", ",", ":", "=",
    "(", ")", "[", "]", ".", "&", "!", "~", "-", "+", "*", "/", "%",
    "<", ">", "^", "|", "?",
};

/* Appends one token's bytes plus the '\n' separator. */
static bool normalize_emit(SC_Buffer *out, const char *data, size_t n)
{
    if (sc_buffer_append(out, data, n) != SC_OK) {
        return false;
    }
    return sc_buffer_append_byte(out, (uint8_t)'\n') == SC_OK;
}

/*
 * Scans one string or character literal starting at [i] (the opening
 * or prefix position) and returns its length. The prefix run (u8,
 * u, U, L, or an identifier-prefix letter sequence) is included when
 * directly attached to the quote. An unterminated literal runs to
 * the end of the line (or the available input).
 */
static size_t normalize_literal_length(const char *in, size_t n,
                                       size_t i)
{
    size_t j = i;
    char quote = '\0';

    /*
     * Prefix letters directly before the quote. The u8 spelling is
     * ONE prefix token (C23 6.4.7; review board W4-R3 F7: excluding
     * digits stopped the scan at the 'u', splitting u8"x" into the
     * identifier u8 and a bare literal — identical on both sides,
     * so it masked a real candidate split as false agreement).
     * Other digits still end the scan (L8"x" is L8 then "x").
     */
    while (j < n && in[j] != '"' && in[j] != '\'' &&
           normalize_is_ident_byte((unsigned char)in[j]) &&
           (!normalize_is_digit((unsigned char)in[j]) ||
            (j == i && in[j] == 'u' && j + 1u < n &&
             in[j + 1u] == '8'))) {
        ++j;
    }
    if (j >= n || (in[j] != '"' && in[j] != '\'')) {
        return 0u; /* not a literal after all */
    }
    quote = in[j];
    ++j;
    while (j < n) {
        if (in[j] == '\\') {
            j += 2u; /* escaped byte (or the escape's first byte) */
            continue;
        }
        if (in[j] == quote) {
            return j + 1u - i;
        }
        /* A raw newline inside an unterminated literal ends the
         * token there; the -E writer never emits one inside a
         * complete literal. */
        if (in[j] == '\n') {
            return j - i;
        }
        ++j;
    }
    return n - i; /* unterminated to end of input */
}

/*
 * Scans one pp-number starting at [i] (a digit or '.' followed by a
 * digit) and returns its length: the maximal [A-Za-z0-9_.'] run,
 * extended by '+'/'-' only after an exponent marker e E p P.
 */
static size_t normalize_ppnumber_length(const char *in, size_t n,
                                        size_t i)
{
    size_t j = i;

    while (j < n) {
        unsigned char byte = (unsigned char)in[j];

        if ((byte == '+' || byte == '-') && j > i) {
            unsigned char prev = (unsigned char)in[j - 1u];

            if (prev == 'e' || prev == 'E' || prev == 'p' ||
                prev == 'P') {
                ++j;
                continue;
            }
            break;
        }
        if (normalize_is_ident_byte(byte) || byte == '.') {
            ++j;
            continue;
        }
        /*
         * C23 6.4.8: a digit separator continues the pp-number only
         * strictly between two digits (review board W4-R3 F7: the
         * previous blanket acceptance made 1'x one token).
         */
        if (byte == (unsigned char)'\'' && j > i && j + 1u < n &&
            normalize_is_digit((unsigned char)in[j + 1u]) &&
            normalize_is_digit((unsigned char)in[j - 1u])) {
            ++j;
            continue;
        }
        break;
    }
    return j - i;
}

bool ct_normalize_tokens(const char *in, size_t n, SC_Buffer *out)
{
    size_t i = 0u;

    if (out == NULL || (in == NULL && n != 0u)) {
        return false;
    }

    while (i < n) {
        /* One line at a time so the linemarker rule stays line
         * scoped; tokenization itself is position driven. */
        size_t end = i;

        while (end < n && in[end] != '\n') {
            ++end;
        }

        if (!normalize_is_linemarker(&in[i], end - i)) {
            size_t j = i;

            while (j < end) {
                unsigned char byte = (unsigned char)in[j];
                size_t token_len = 0u;

                if (normalize_is_space(byte)) {
                    ++j;
                    continue;
                }
                /* Literals: a directly attached prefix letter run
                 * (u8, u, U, L) or the quote itself. */
                if (byte == '"' || byte == '\'' ||
                    ((byte == 'u' || byte == 'U' || byte == 'L') &&
                     (token_len = normalize_literal_length(in, end,
                                                           j)) != 0u)) {
                    if (token_len == 0u) {
                        token_len = normalize_literal_length(in, end,
                                                             j);
                    }
                    if (token_len == 0u) {
                        token_len = 1u; /* lone quote byte */
                    }
                    if (!normalize_emit(out, &in[j], token_len)) {
                        return false;
                    }
                    j += token_len;
                    continue;
                }
                if (normalize_is_digit(byte) ||
                    (byte == '.' && j + 1u < end &&
                     normalize_is_digit((unsigned char)in[j + 1u]))) {
                    token_len = normalize_ppnumber_length(in, end, j);
                    if (!normalize_emit(out, &in[j], token_len)) {
                        return false;
                    }
                    j += token_len;
                    continue;
                }
                if (normalize_is_ident_byte(byte)) {
                    size_t k = j;

                    while (k < end &&
                           normalize_is_ident_byte(
                               (unsigned char)in[k])) {
                        ++k;
                    }
                    if (!normalize_emit(out, &in[j], k - j)) {
                        return false;
                    }
                    j = k;
                    continue;
                }
                {
                    size_t best = 0u;
                    size_t p;

                    for (p = 0u;
                         p < sizeof(normalize_punctuators) /
                                 sizeof(normalize_punctuators[0]);
                         ++p) {
                        const char *spelling =
                            normalize_punctuators[p];
                        size_t len = 0u;

                        while (spelling[len] != '\0') {
                            ++len;
                        }
                        if (len > best && j + len <= end) {
                            size_t q;

                            for (q = 0u; q < len; ++q) {
                                if (in[j + q] != spelling[q]) {
                                    break;
                                }
                            }
                            if (q == len) {
                                best = len;
                            }
                        }
                    }
                    if (best == 0u) {
                        best = 1u; /* unknown single byte token */
                    }
                    if (!normalize_emit(out, &in[j], best)) {
                        return false;
                    }
                    j += best;
                }
            }
        }

        i = (end < n) ? end + 1u : n;
    }
    return true;
}
