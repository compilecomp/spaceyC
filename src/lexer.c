#include "lexer.h"

#include <stddef.h>

#include "lexer_kwtable.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"
/*
 * Lexer (design sections 2.1 and 3.3). Streaming single-token
 * production: sc_lexer_next returns one token at a time; the fixed
 * lookahead token ring is built by the parser stage in wave 2 on top
 * of this interface, exactly as design section 3.1 shows the lexer
 * feeding a token ring. The lexer itself never holds more than the
 * token it is producing.
 *
 * The observable translation-phase order inside the scan loop is
 * (design section 2.1):
 *   1. Newline normalization: \n, \r\n, and lone \r each count as one
 *      newline. Token offsets are byte offsets into the ORIGINAL
 *      mapped buffer (documented; the buffer is never rewritten, so
 *      zero-copy offsets remain valid — C standard section 59.1).
 *   2. Backslash-newline splicing BEFORE comment recognition: a line
 *      ending in a backslash continues // comments onto the next line,
 *      and a splice inside a token is skipped over.
 *   3. Comments become a single whitespace boundary: no token is
 *      produced, but a comment between two adjacent tokens separates
 *      them ("int" then "x" when a comment sits between).
 *
 * Diagnostics: the lexer input carries only file_id and bytes; there
 * is no manager pointer to compute line/column from an offset, so
 * lexical diagnostics are emitted with SC_SourceLocation{file_id, 0,
 * 0} in wave 1. Source-located diagnostics are the parser stage's
 * job in wave 2 (it owns both the token stream and the manager).
 *
 * Adjacent string-literal concatenation is a translation phase after
 * macro expansion (design section 2.1 "Literals"); the lexer
 * produces one SC_TOKEN_STRING_CONST per literal and the wave-2
 * preprocessor/parser concatenates.
 *
 * No allocation happens per token; no stdio; no VLA; no recursion.
 */

#define SC_LEXER_MAX_ERROR_TOKENS 64u

/*
 * The active lexer state IS the snapshot record declared in lexer.h
 * (identical members). Suspending and resuming the single active
 * instance is a by-value copy of this record; no second instance
 * exists to shadow.
 */
typedef SC_LexerSnapshot SC_LexerState;

static SC_LexerState sc_lexer_instance;
static bool sc_lexer_live;

SC_Lexer *sc_lexer_create(const SC_LexerInput *input)
{
    if (input == NULL || input->input == NULL) {
        return NULL;
    }
    sc_lexer_instance.file_id = input->file_id;
    sc_lexer_instance.data = (const unsigned char *)input->input->data;
    sc_lexer_instance.length = input->input->length;
    if (sc_lexer_instance.data == NULL && sc_lexer_instance.length != 0u) {
        return NULL;
    }
    sc_lexer_instance.position = 0u;
    sc_lexer_instance.token_count = 0u;
    sc_lexer_instance.error_count = 0u;
    sc_lexer_instance.eof_emitted = false;
    sc_lexer_instance.ws_pending = false;
    sc_lexer_instance.line_pending = false;
    sc_lexer_live = true;
    return (SC_Lexer *)&sc_lexer_instance;
}

void sc_lexer_destroy(SC_Lexer *lexer)
{
    if (lexer != NULL) {
        sc_lexer_live = false;
    }
}

/* ---- diagnostics ---------------------------------------------------- */

/* Local C-string length; avoids stdio and hidden libc allocation. */
static size_t sc_lexer_cstr_len(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static void sc_lexer_diag(SC_LexerState *lx, const char *message)
{
    SC_SourceLocation location;
    location.file_id = lx->file_id;
    location.line = 0u; /* wave 1: parser stage resolves locations */
    location.column = 0u;
    SC_String text;
    text.data = message;
    text.length = sc_lexer_cstr_len(message);
    sc_diag_emit(SC_DIAG_ERROR, location, text);
}

static void sc_lexer_error_token(SC_LexerState *lx, SC_Token *out,
                                  const char *message)
{
    out->kind = SC_TOKEN_ERROR;
    out->flags = SC_TOKEN_FLAG_NONE;
    if (lx->error_count < SC_LEXER_MAX_ERROR_TOKENS) {
        sc_lexer_diag(lx, message);
    }
    lx->error_count++;
}

/* ---- phase helpers --------------------------------------------------- */

static bool sc_lexer_at_end(const SC_LexerState *lx, size_t pos)
{
    return pos >= lx->length;
}

static unsigned char sc_lexer_peek_at(const SC_LexerState *lx, size_t pos)
{
    return pos < lx->length ? lx->data[pos] : (unsigned char)'\0';
}

/*
 * Advances past one newline at pos, treating \r\n as one newline
 * (phase 1). Returns the position after the newline, or pos when the
 * byte at pos is not a newline byte.
 */
static size_t sc_lexer_skip_newline(const SC_LexerState *lx, size_t pos)
{
    if (lx->data[pos] == (unsigned char)'\r') {
        return pos + ((pos + 1u < lx->length &&
                       lx->data[pos + 1u] == (unsigned char)'\n')
                          ? 2u
                          : 1u);
    }
    if (lx->data[pos] == (unsigned char)'\n') {
        return pos + 1u;
    }
    return pos;
}

/*
 * Phase 2: skips a backslash-newline splice at pos. A backslash
 * followed by (possibly \r\n normalized) newline removes both bytes
 * from the stream view. Returns the position after the splice, or
 * pos when there is no splice at pos.
 */
static size_t sc_lexer_skip_splice(const SC_LexerState *lx, size_t pos)
{
    if (sc_lexer_peek_at(lx, pos) != (unsigned char)'\\') {
        return pos;
    }
    size_t next = pos + 1u;
    if (sc_lexer_at_end(lx, next)) {
        return pos;
    }
    size_t after = sc_lexer_skip_newline(lx, next);
    return after != next ? after : pos;
}

/*
 * Phase 2 order guarantee: splicing applies before comment
 * recognition. This returns the next logical position after any
 * number of splices at pos.
 */
static size_t sc_lexer_skip_splices(const SC_LexerState *lx, size_t pos)
{
    for (;;) {
        size_t next = sc_lexer_skip_splice(lx, pos);
        if (next == pos) {
            return pos;
        }
        pos = next;
    }
}

/* Returns true when the byte at pos is a newline under phase 1. */
static bool sc_lexer_is_newline_at(const SC_LexerState *lx, size_t pos)
{
    return pos < lx->length &&
           (lx->data[pos] == (unsigned char)'\n' ||
            lx->data[pos] == (unsigned char)'\r');
}

/* Returns true for space/tab/form-feed/vertical-tab whitespace. */
static bool sc_lexer_is_space(unsigned char c)
{
    return c == (unsigned char)' ' || c == (unsigned char)'\t' ||
           c == (unsigned char)'\f' || c == (unsigned char)'\v';
}

/* ---- character classes ----------------------------------------------- */

static bool sc_lexer_is_ident_start(unsigned char c)
{
    return (c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
           (c >= (unsigned char)'a' && c <= (unsigned char)'z') ||
           c == (unsigned char)'_';
}

static bool sc_lexer_is_ident_continue(unsigned char c)
{
    return sc_lexer_is_ident_start(c) ||
           (c >= (unsigned char)'0' && c <= (unsigned char)'9');
}

static bool sc_lexer_is_digit(unsigned char c)
{
    return c >= (unsigned char)'0' && c <= (unsigned char)'9';
}

static bool sc_lexer_is_hex_digit(unsigned char c)
{
    return sc_lexer_is_digit(c) ||
           (c >= (unsigned char)'a' && c <= (unsigned char)'f') ||
           (c >= (unsigned char)'A' && c <= (unsigned char)'F');
}

/* ---- keyword lookup --------------------------------------------------- */

static bool sc_lexer_keyword_match(const unsigned char *text, size_t length,
                                   uint16_t *kind)
{
    for (size_t i = 0u; i < sc_keyword_table_count; ++i) {
        const char *spelling = sc_keyword_table[i].spelling;
        size_t spelling_len = sc_lexer_cstr_len(spelling);
        if (spelling_len != length) {
            continue;
        }
        if (sc_memcmp(text, spelling, length) == 0) {
            *kind = sc_keyword_table[i].kind;
            return true;
        }
    }
    return false;
}

/* ---- token record helpers -------------------------------------------- */

static void sc_lexer_make_token(SC_LexerState *lx, SC_Token *out,
                                uint16_t kind, uint64_t start, size_t end,
                                uint16_t flags)
{
    out->kind = kind;
    out->offset = start;
    out->length = (uint32_t)(end - start);
    out->file_id = lx->file_id;
    out->value = 0u; /* unused in wave 1 (per plan) */
    out->flags = flags;
    /* BOL is set on the FIRST token after any newline crossing and on
     * the very first token of the file; splices alone do not confer
     * it (phase 2 joins lines before directive recognition). */
    if (lx->token_count == 0u || lx->line_pending) {
        out->flags |= SC_TOKEN_FLAG_BOL;
        lx->line_pending = false;
    }
    /* Stringize spacing input (C23 6.10.5.1p4): the token was
     * preceded by whitespace or a comment in the source. Cleared
     * here so the flag describes THIS token only. */
    if (lx->ws_pending) {
        out->flags |= SC_TOKEN_FLAG_HAD_WS;
        lx->ws_pending = false;
    }
}

/* ---- comments (phase 3, after splicing) ------------------------------- */

/*
 * Consumes a comment starting at start (which points at '/' of "//" or
 * "slash-star"), applying phase-2 splices inside the comment and
 * phase-1 newline normalization. Sets *unterminated on input end
 * before the comment closes. Returns the position after the comment.
 */
static size_t sc_lexer_scan_comment(SC_LexerState *lx, size_t start,
                                    bool *unterminated)
{
    /* Past the comment opener: the second opener byte is the next
     * LOGICAL byte after the slash (a splice may sit between them). */
    size_t pos = sc_lexer_skip_splices(lx, start + 1u);
    unsigned char opener = sc_lexer_peek_at(lx, pos);
    ++pos;
    if (opener == (unsigned char)'/') {
        /* Line comment: runs to the next newline; a splice inside it
         * continues the comment onto the next physical line. */
        for (;;) {
            pos = sc_lexer_skip_splices(lx, pos);
            if (sc_lexer_at_end(lx, pos)) {
                *unterminated = false; /* EOF ends a line comment */
                return pos;
            }
            if (sc_lexer_is_newline_at(lx, pos)) {
                *unterminated = false;
                return sc_lexer_skip_newline(lx, pos);
            }
            ++pos;
        }
    }
    /* Block comment. */
    for (;;) {
        pos = sc_lexer_skip_splices(lx, pos);
        if (sc_lexer_at_end(lx, pos)) {
            *unterminated = true;
            return pos;
        }
        if (lx->data[pos] == (unsigned char)'*' &&
            sc_lexer_peek_at(lx, pos + 1u) == (unsigned char)'/') {
            *unterminated = false;
            return pos + 2u;
        }
        ++pos;
    }
}

/* ---- pp-numbers (C grammar: pp-number covers integers and floats) ----- */

/*
 * Scans a pp-number starting at start. Per the C translation phases,
 * a pp-number is scanned as ONE SC_TOKEN_PP_NUMBER token; the lexer
 * does not type it (design section 2.1: the lexer MUST NOT choose a
 * type using host integer types). Validation performed here:
 * digit separators must sit between digits.
 *
 * Grammar followed (pp-number):
 *   pp-number: digit
 *            | pp-number digit
 *            | pp-number identifier-nondigit   (not in ASCII profile)
 *            | pp-number ' digit
 *            | pp-number e sign / E sign / p sign / P sign
 *            | pp-number .   (and pp-number starting with .)
 * The '.' start case is handled by the caller.
 */
static size_t sc_lexer_scan_pp_number(SC_LexerState *lx, size_t start,
                                      SC_Token *out, bool *is_error)
{
    size_t pos = start;
    bool is_hex = false;

    /* Radix prefix after a leading 0: 0x/0X hex, 0b/0B binary. The
     * x/X markers are not hex digits themselves, so consume them here
     * or 0xFF would split into "0" and an identifier. a-f/A-F are
     * digits only in a hex radix: in 1e+10 the 'e' is an exponent
     * marker, not a hex digit. */
    if (pos + 1u < lx->length && lx->data[pos] == (unsigned char)'0') {
        unsigned char radix = lx->data[pos + 1u];
        if (radix == (unsigned char)'x' || radix == (unsigned char)'X') {
            pos += 2u;
            is_hex = true;
        } else if (radix == (unsigned char)'b' || radix == (unsigned char)'B') {
            pos += 2u;
        }
    }

    for (;;) {
        unsigned char c = sc_lexer_peek_at(lx, pos);

        if (sc_lexer_is_digit(c) ||
            (is_hex && sc_lexer_is_hex_digit(c)) ||
            c == (unsigned char)'.') {
            ++pos;
            continue;
        }
        if (c == (unsigned char)'\'') {
            /* Separator: valid only when between digits or hex digits
             * on both sides. Both neighbors must already be part of
             * the pp-number (the left one is; the right one must be). */
            unsigned char next = sc_lexer_peek_at(lx, pos + 1u);
            if (pos == start || !sc_lexer_is_hex_digit(next)) {
                *is_error = true;
                ++pos; /* consume the stray quote to make progress */
                continue;
            }
            /* Also invalid when the previous byte was not a digit:
             * 1.' or 1e' are malformed. */
            unsigned char prev = lx->data[pos - 1u];
            if (!sc_lexer_is_hex_digit(prev)) {
                *is_error = true;
                ++pos;
                continue;
            }
            pos += 2u; /* skip ' and the digit after it */
            continue;
        }
        if ((c == (unsigned char)'e') || (c == (unsigned char)'E') ||
            (c == (unsigned char)'p') || (c == (unsigned char)'P')) {
            unsigned char next = sc_lexer_peek_at(lx, pos + 1u);
            if (next == (unsigned char)'+' || next == (unsigned char)'-') {
                pos += 2u;
                continue;
            }
            /* plain e/E/p/P followed by digits continues below */
            if (sc_lexer_is_hex_digit(next)) {
                ++pos;
                continue;
            }
            break; /* e.g. 1ex: identifier boundary per C rules */
        }
        if (c == (unsigned char)'u' || c == (unsigned char)'U' ||
            c == (unsigned char)'l' || c == (unsigned char)'L' ||
            c == (unsigned char)'f' || c == (unsigned char)'F' ||
            c == (unsigned char)'z' || c == (unsigned char)'Z') {
            /*
             * Suffix letters consume greedily in valid orders; the
             * pp-number grammar allows any of them, and suffix
             * order validation is semantic (wave 2+). z/Z are the
             * C23 size_t suffix family (z, uz, zu; the M5 constant
             * layer types them; the expression tests found the
             * gap that split `1zu` into a number and an
             * identifier).
             */
            ++pos;
            continue;
        }
        /* A backslash-newline splice inside a pp-number is spliced. */
        {
            size_t spliced = sc_lexer_skip_splice(lx, pos);
            if (spliced != pos) {
                pos = spliced;
                continue;
            }
        }
        break;
    }

    sc_lexer_make_token(lx, out, SC_TOKEN_PP_NUMBER, (uint64_t)start, pos,
                        SC_TOKEN_FLAG_NONE);
    return pos;
}

/* ---- literals --------------------------------------------------------- */

/*
 * Scans a quoted literal (char or string) starting at the opening
 * quote. Returns the position after the closing quote, or the input
 * end when unterminated (with *terminated=false). Splices inside the
 * literal are consumed so a backslash-newline inside a string stays
 * inside the string.
 */
static size_t sc_lexer_scan_quoted(SC_LexerState *lx, size_t quote_pos,
                                  bool is_string, bool *terminated,
                                  bool *flawed)
{
    unsigned char quote = is_string ? (unsigned char)'"'
                                    : (unsigned char)'\'';
    size_t pos = quote_pos + 1u;
    for (;;) {
        pos = sc_lexer_skip_splices(lx, pos);
        if (sc_lexer_at_end(lx, pos)) {
            *terminated = false;
            return pos;
        }
        unsigned char c = lx->data[pos];
        if (c == quote) {
            *terminated = true;
            return pos + 1u;
        }
        if (c == (unsigned char)'\\') {
            /* Escape sequence: the wave-1 profile allows \n \t \\ \' \"
             * \0 \a \b \f \r \v \xHH and \ooo octal. Validation of the
             * escape body happens here so an unknown escape produces
             * one error token covering the literal. */
            size_t body = pos + 1u;
            if (sc_lexer_at_end(lx, body)) {
                *terminated = false;
                return body;
            }
            unsigned char e = lx->data[body];
            if (e == (unsigned char)'x') {
                size_t hex = body + 1u;
                size_t digits = 0u;
                while (sc_lexer_is_hex_digit(sc_lexer_peek_at(lx, hex))) {
                    ++hex;
                    ++digits;
                }
                if (digits == 0u) {
                    /* \x with no hex digits: malformed escape. */
                    *flawed = true;
                }
                pos = hex;
                continue;
            }
            if (e >= (unsigned char)'0' && e <= (unsigned char)'7') {
                size_t oct = body;
                size_t digits = 0u;
                while (digits < 3u &&
                       sc_lexer_peek_at(lx, oct) >= (unsigned char)'0' &&
                       sc_lexer_peek_at(lx, oct) <= (unsigned char)'7') {
                    ++oct;
                    ++digits;
                }
                pos = oct;
                continue;
            }
            switch (e) {
            case (unsigned char)'n': case (unsigned char)'t':
            case (unsigned char)'\\': case (unsigned char)'\'':
            case (unsigned char)'"': case (unsigned char)'0':
            case (unsigned char)'a': case (unsigned char)'b':
            case (unsigned char)'f': case (unsigned char)'r':
            case (unsigned char)'v':
                pos = body + 1u;
                continue;
            default:
                /* Unknown escape: C requires a diagnostic. Consume
                 * the backslash and the unknown character, mark the
                 * literal as flawed, and continue scanning so the
                 * closing quote is still found; the caller turns the
                 * flag into an error token. */
                pos = body + 1u;
                *flawed = true;
                continue;
            }
        }
        if (is_string && c == (unsigned char)'\n') {
            /* A raw newline in a string literal: C requires a
             * diagnostic; treat as unterminated for wave 1. */
            *terminated = false;
            return pos;
        }
        if (!is_string && c == (unsigned char)'\n') {
            *terminated = false;
            return pos;
        }
        ++pos;
    }
}

/* ---- punctuators ------------------------------------------------------ */

typedef struct {
    const char *spelling; /* ASCII, digraphs included */
    uint16_t length;
    uint16_t kind;
    uint16_t flags;
} SC_Punctuator;

/*
 * Longest-match-first punctuator table. Digraph spellings map to the
 * corresponding primary kind and set SC_TOKEN_FLAG_DIGRAPH.
 * %:%: is the digraph for ##, and %: the digraph for #.
 */
static const SC_Punctuator sc_punctuator_table[] = {
    { "%:%:", 4, SC_TOKEN_HASHHASH, SC_TOKEN_FLAG_DIGRAPH },
    { "...", 3, SC_TOKEN_ELLIPSIS, SC_TOKEN_FLAG_NONE },
    { ">>=", 3, SC_TOKEN_RSHIFTEQ, SC_TOKEN_FLAG_NONE },
    { "<<=", 3, SC_TOKEN_LSHIFTEQ, SC_TOKEN_FLAG_NONE },
    { "->", 2, SC_TOKEN_ARROW, SC_TOKEN_FLAG_NONE },
    { "++", 2, SC_TOKEN_PLUSPLUS, SC_TOKEN_FLAG_NONE },
    { "--", 2, SC_TOKEN_MINUSMINUS, SC_TOKEN_FLAG_NONE },
    { "<<", 2, SC_TOKEN_LSHIFT, SC_TOKEN_FLAG_NONE },
    { ">>", 2, SC_TOKEN_RSHIFT, SC_TOKEN_FLAG_NONE },
    { "<=", 2, SC_TOKEN_LE, SC_TOKEN_FLAG_NONE },
    { ">=", 2, SC_TOKEN_GE, SC_TOKEN_FLAG_NONE },
    { "==", 2, SC_TOKEN_EQ, SC_TOKEN_FLAG_NONE },
    { "!=", 2, SC_TOKEN_NE, SC_TOKEN_FLAG_NONE },
    { "&&", 2, SC_TOKEN_ANDAND, SC_TOKEN_FLAG_NONE },
    { "||", 2, SC_TOKEN_OROR, SC_TOKEN_FLAG_NONE },
    { "*=", 2, SC_TOKEN_MULEQ, SC_TOKEN_FLAG_NONE },
    { "/=", 2, SC_TOKEN_DIVEQ, SC_TOKEN_FLAG_NONE },
    { "%=", 2, SC_TOKEN_MODEQ, SC_TOKEN_FLAG_NONE },
    { "+=", 2, SC_TOKEN_ADDEQ, SC_TOKEN_FLAG_NONE },
    { "-=", 2, SC_TOKEN_SUBEQ, SC_TOKEN_FLAG_NONE },
    { "&=", 2, SC_TOKEN_ANDEQ, SC_TOKEN_FLAG_NONE },
    { "^=", 2, SC_TOKEN_CARETEQ, SC_TOKEN_FLAG_NONE },
    { "|=", 2, SC_TOKEN_PIPEEQ, SC_TOKEN_FLAG_NONE },
    { "##", 2, SC_TOKEN_HASHHASH, SC_TOKEN_FLAG_NONE },
    { "<:", 2, SC_TOKEN_LBRACKET, SC_TOKEN_FLAG_DIGRAPH },
    { ":>", 2, SC_TOKEN_RBRACKET, SC_TOKEN_FLAG_DIGRAPH },
    { "<%", 2, SC_TOKEN_LBRACE, SC_TOKEN_FLAG_DIGRAPH },
    { "%>", 2, SC_TOKEN_RBRACE, SC_TOKEN_FLAG_DIGRAPH },
    { "%:", 2, SC_TOKEN_HASH, SC_TOKEN_FLAG_DIGRAPH },
    { "[", 1, SC_TOKEN_LBRACKET, SC_TOKEN_FLAG_NONE },
    { "]", 1, SC_TOKEN_RBRACKET, SC_TOKEN_FLAG_NONE },
    { "(", 1, SC_TOKEN_LPAREN, SC_TOKEN_FLAG_NONE },
    { ")", 1, SC_TOKEN_RPAREN, SC_TOKEN_FLAG_NONE },
    { "{", 1, SC_TOKEN_LBRACE, SC_TOKEN_FLAG_NONE },
    { "}", 1, SC_TOKEN_RBRACE, SC_TOKEN_FLAG_NONE },
    { ".", 1, SC_TOKEN_PERIOD, SC_TOKEN_FLAG_NONE },
    { "&", 1, SC_TOKEN_AMP, SC_TOKEN_FLAG_NONE },
    { "*", 1, SC_TOKEN_STAR, SC_TOKEN_FLAG_NONE },
    { "+", 1, SC_TOKEN_PLUS, SC_TOKEN_FLAG_NONE },
    { "-", 1, SC_TOKEN_MINUS, SC_TOKEN_FLAG_NONE },
    { "~", 1, SC_TOKEN_TILDE, SC_TOKEN_FLAG_NONE },
    { "!", 1, SC_TOKEN_BANG, SC_TOKEN_FLAG_NONE },
    { "/", 1, SC_TOKEN_SLASH, SC_TOKEN_FLAG_NONE },
    { "%", 1, SC_TOKEN_PERCENT, SC_TOKEN_FLAG_NONE },
    { "<", 1, SC_TOKEN_LT, SC_TOKEN_FLAG_NONE },
    { ">", 1, SC_TOKEN_GT, SC_TOKEN_FLAG_NONE },
    { "^", 1, SC_TOKEN_CARET, SC_TOKEN_FLAG_NONE },
    { "|", 1, SC_TOKEN_PIPE, SC_TOKEN_FLAG_NONE },
    { "?", 1, SC_TOKEN_QUESTION, SC_TOKEN_FLAG_NONE },
    { ":", 1, SC_TOKEN_COLON, SC_TOKEN_FLAG_NONE },
    { ";", 1, SC_TOKEN_SEMICOLON, SC_TOKEN_FLAG_NONE },
    { "=", 1, SC_TOKEN_ASSIGN, SC_TOKEN_FLAG_NONE },
    { ",", 1, SC_TOKEN_COMMA, SC_TOKEN_FLAG_NONE },
    { "#", 1, SC_TOKEN_HASH, SC_TOKEN_FLAG_NONE },
};

#define SC_PUNCTUATOR_TABLE_COUNT \
    (sizeof(sc_punctuator_table) / sizeof(sc_punctuator_table[0]))

/* Maximal munch: longest spellings first in the table above.
 * Splice-aware: phase 2 joins bytes before phase 4 tokenization, so
 * "=\<NL>=" is one == token and "<\<NL>%" is the digraph <%.
 * The next up-to-4 LOGICAL bytes are gathered (skipping splice
 * pairs) and matched against the table; the token's byte span runs
 * from pos to the end of the matched spelling INCLUDING the spliced
 * pairs it spans (the honest zero-copy span of the logical token). */
static size_t sc_lexer_scan_punctuator(SC_LexerState *lx, size_t pos,
                                       SC_Token *out)
{
    unsigned char logical[4];
    size_t ends[4]; /* original-buffer position after each logical byte */
    size_t count = 0u;
    size_t cursor = pos;

    while (count < 4u) {
        cursor = sc_lexer_skip_splices(lx, cursor);
        if (sc_lexer_at_end(lx, cursor)) {
            break;
        }
        logical[count] = lx->data[cursor];
        ++cursor;
        ends[count] = cursor;
        ++count;
    }

    for (size_t i = 0u; i < SC_PUNCTUATOR_TABLE_COUNT; ++i) {
        const SC_Punctuator *p = &sc_punctuator_table[i];
        size_t len = (size_t)p->length;

        if (len == 0u || len > count) {
            continue;
        }
        bool match = true;
        for (size_t j = 0u; j < len; ++j) {
            if (logical[j] != (unsigned char)p->spelling[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            sc_lexer_make_token(lx, out, p->kind, (uint64_t)pos,
                                ends[len - 1u], p->flags);
            return ends[len - 1u];
        }
    }
    return pos; /* no punctuator matched */
}

/* ---- main scan -------------------------------------------------------- */

static bool sc_lexer_has_prefix(SC_LexerState *lx, size_t pos,
                                const char *prefix, size_t prefix_len)
{
    if (pos + prefix_len + 1u > lx->length) {
        return false;
    }
    if (sc_memcmp(&lx->data[pos], prefix, prefix_len) != 0) {
        return false;
    }
    /* The byte after the prefix must be the quote so a lone prefix
     * like an identifier "u8x" does not match. */
    return lx->data[pos + prefix_len] == (unsigned char)'"' ||
           lx->data[pos + prefix_len] == (unsigned char)'\'';
}

static SC_Status sc_lexer_scan_impl(SC_LexerState *lx, SC_Token *out)
{
    size_t pos = lx->position;

    /* Skip whitespace, comments, and splices. A comment acts as a
     * single whitespace boundary between tokens (phase 3); it must
     * separate adjacent tokens without producing one itself. */
    for (;;) {
        pos = sc_lexer_skip_splices(lx, pos);
        if (sc_lexer_at_end(lx, pos)) {
            break;
        }
        unsigned char c = lx->data[pos];
        if (sc_lexer_is_newline_at(lx, pos)) {
            pos = sc_lexer_skip_newline(lx, pos);
            lx->line_pending = true; /* next token begins a logical line */
            lx->ws_pending = true;
            continue;
        }
        if (sc_lexer_is_space(c)) {
            ++pos;
            lx->ws_pending = true;
            continue;
        }
        if (c == (unsigned char)'/') {
            /* Phase 2 before phase 3: the byte after the slash is the
             * next LOGICAL byte, i.e. after any splice. "/\<NL>/" is a
             * line comment opener, "/\<NL>*" a block comment opener. */
            size_t logical_next = sc_lexer_skip_splices(lx, pos + 1u);
            if (sc_lexer_peek_at(lx, logical_next) == (unsigned char)'/' ||
                sc_lexer_peek_at(lx, logical_next) == (unsigned char)'*') {
                bool unterminated = false;
                size_t after = sc_lexer_scan_comment(lx, pos, &unterminated);
                if (unterminated) {
                    lx->position = after;
                    sc_lexer_error_token(lx, out,
                                         "unterminated block comment");
                    lx->token_count++;
                    return SC_OK;
                }
                /* Comment replaced by one whitespace char: continue the
                 * skip loop so the comment separates adjacent tokens;
                 * a comment IS a whitespace occurrence for stringize
                 * spacing (phase 3; C23 6.10.5.1p4). */
                pos = after;
                lx->ws_pending = true;
                continue;
            }
        }
        break; /* real token start */
    }

    if (sc_lexer_at_end(lx, pos)) {
        if (lx->eof_emitted) {
            /* EOF is produced exactly once, then repeated. */
            sc_lexer_make_token(lx, out, SC_TOKEN_EOF,
                                (uint64_t)lx->length, lx->length,
                                SC_TOKEN_FLAG_NONE);
        } else {
            lx->eof_emitted = true;
            sc_lexer_make_token(lx, out, SC_TOKEN_EOF, (uint64_t)pos, pos,
                                SC_TOKEN_FLAG_NONE);
        }
        lx->token_count++;
        return SC_OK;
    }

    size_t start = pos;
    unsigned char c = lx->data[pos];

    /* Char and string constants, including prefixed forms. These
     * checks run BEFORE the identifier branch: L"a" is one
     * preprocessing token by maximal munch, not identifier L
     * followed by a string. */
    {
        bool prefix_seen = false;
        size_t advance = 0u;
        if (c == (unsigned char)'\'') {
            prefix_seen = false;
            advance = 0u;
        } else if (sc_lexer_has_prefix(lx, pos, "u8", 2u) &&
                   lx->data[pos + 2u] == (unsigned char)'\'') {
            prefix_seen = true;
            advance = 2u;
        } else if (sc_lexer_has_prefix(lx, pos, "u", 1u) &&
                   lx->data[pos + 1u] == (unsigned char)'\'') {
            prefix_seen = true;
            advance = 1u;
        } else if (sc_lexer_has_prefix(lx, pos, "U", 1u) &&
                   lx->data[pos + 1u] == (unsigned char)'\'') {
            prefix_seen = true;
            advance = 1u;
        } else if (sc_lexer_has_prefix(lx, pos, "L", 1u) &&
                   lx->data[pos + 1u] == (unsigned char)'\'') {
            prefix_seen = true;
            advance = 1u;
        } else if (c == (unsigned char)'"') {
            /* string handled below */
            advance = 0u;
        }
        if (c == (unsigned char)'\'' || (prefix_seen && advance > 0u)) {
            size_t quote_pos = pos + advance;
            bool terminated = true;
            bool flawed = false;
            size_t end = sc_lexer_scan_quoted(lx, quote_pos, false,
                                              &terminated, &flawed);
            if (!terminated) {
                lx->position = end;
                sc_lexer_error_token(lx, out,
                                     "unterminated character constant");
                lx->token_count++;
                return SC_OK;
            }
            /* Multi-char constants are scanned but diagnosed. */
            size_t inner_start = quote_pos + 1u;
            size_t inner_end = end - 1u;
            size_t count = 0u;
            for (size_t i = inner_start; i < inner_end; ++i) {
                if (lx->data[i] != (unsigned char)'\\' ||
                    i + 1u >= inner_end) {
                    ++count;
                } else if (lx->data[i + 1u] == (unsigned char)'\\' ||
                           lx->data[i + 1u] == (unsigned char)'\'' ||
                           lx->data[i + 1u] == (unsigned char)'"') {
                    ++count; /* escaped single char counts once */
                    ++i;
                } else {
                    /* other escapes counted by their body length */
                    size_t step = 2u;
                    unsigned char e = lx->data[i + 1u];
                    if (e == (unsigned char)'x') {
                        size_t j = i + 2u;
                        while (j < inner_end &&
                               sc_lexer_is_hex_digit(lx->data[j])) {
                            ++j;
                        }
                        step = j - i;
                    } else if (e >= (unsigned char)'0' &&
                               e <= (unsigned char)'7') {
                        size_t j = i + 1u;
                        size_t digits = 0u;
                        while (digits < 3u && j < inner_end &&
                               lx->data[j] >= (unsigned char)'0' &&
                               lx->data[j] <= (unsigned char)'7') {
                            ++j;
                            ++digits;
                        }
                        step = j - i;
                    }
                    count += step > 0u ? 1u : 0u;
                    i += step - 1u;
                }
            }
            if (count > 1u || flawed) {
                sc_lexer_diag(lx, flawed
                                    ? "invalid escape sequence in character constant"
                                    : "multi-character constant unsupported");
                lx->error_count++;
                sc_lexer_make_token(lx, out, SC_TOKEN_ERROR,
                                    (uint64_t)pos, end,
                                    prefix_seen ? SC_TOKEN_FLAG_PREFIXED
                                                : SC_TOKEN_FLAG_NONE);
                lx->position = end;
                lx->token_count++;
                return SC_OK;
            }
            sc_lexer_make_token(lx, out, SC_TOKEN_CHAR_CONST, (uint64_t)pos,
                                end,
                                prefix_seen ? SC_TOKEN_FLAG_PREFIXED
                                            : SC_TOKEN_FLAG_NONE);
            if (prefix_seen) {
                /* L/u/U/u8 char constants are unsupported in wave 1:
                 * diagnose but keep the token so parsing continues. */
                sc_lexer_diag(lx,
                              "prefixed character constant unsupported");
                lx->error_count++;
            }
            lx->position = end;
            lx->token_count++;
            return SC_OK;
        }
    }

    /* String constants, including prefixed forms. */
    {
        size_t advance = 0u;
        bool prefix_seen = false;
        if (c == (unsigned char)'"') {
            advance = 0u;
            prefix_seen = false;
        } else if (lx->length > pos + 2u &&
                   lx->data[pos] == (unsigned char)'u' &&
                   lx->data[pos + 1u] == (unsigned char)'8' &&
                   lx->data[pos + 2u] == (unsigned char)'"') {
            advance = 2u;
            prefix_seen = true;
        } else if (lx->length > pos + 1u &&
                   (lx->data[pos] == (unsigned char)'u' ||
                    lx->data[pos] == (unsigned char)'U' ||
                    lx->data[pos] == (unsigned char)'L') &&
                   lx->data[pos + 1u] == (unsigned char)'"') {
            advance = 1u;
            prefix_seen = true;
        }
        if (c == (unsigned char)'"' || (prefix_seen && advance > 0u)) {
            size_t quote_pos = pos + advance;
            bool terminated = true;
            bool flawed = false;
            size_t end = sc_lexer_scan_quoted(lx, quote_pos, true,
                                              &terminated, &flawed);
            if (!terminated) {
                lx->position = end;
                sc_lexer_error_token(lx, out, "unterminated string literal");
                lx->token_count++;
                return SC_OK;
            }
            if (flawed) {
                /* Escape validation failed somewhere in the literal:
                 * one error token covering the whole literal. */
                sc_lexer_diag(lx, "invalid escape sequence in string literal");
                lx->error_count++;
                sc_lexer_make_token(lx, out, SC_TOKEN_ERROR,
                                    (uint64_t)pos, end,
                                    prefix_seen ? SC_TOKEN_FLAG_PREFIXED
                                                : SC_TOKEN_FLAG_NONE);
                lx->position = end;
                lx->token_count++;
                return SC_OK;
            }
            sc_lexer_make_token(lx, out, SC_TOKEN_STRING_CONST,
                                (uint64_t)pos, end,
                                prefix_seen ? SC_TOKEN_FLAG_PREFIXED
                                            : SC_TOKEN_FLAG_NONE);
            lx->position = end;
            lx->token_count++;
            return SC_OK;
        }
    }

    /* Identifier or keyword. Splices inside an identifier join the
     * pieces into ONE token. Runs AFTER the literal-prefix branch
     * above so L"a" is one preprocessing token, not identifier L.
     *
     * Keyword matching runs on the JOINED spelling (phase 2 before
     * phase 4): "in\<NL>t" is the keyword int. The joined bytes are
     * gathered into a bounded stack buffer; only keyword matching
     * uses it, and the longest keyword spelling is 13 bytes, so
     * identifiers longer than the buffer simply skip the keyword
     * check (they are identifiers by length alone). The token's
     * byte span is [start, end) INCLUDING the splice pairs: that is
     * the honest zero-copy span of the logical token; consumers
     * that need the joined spelling re-read it skipping splices. */
    if (sc_lexer_is_ident_start(c)) {
#define SC_LEXER_IDENT_JOIN_MAX 16u
        unsigned char joined[SC_LEXER_IDENT_JOIN_MAX];
        size_t joined_len = 0u;
        size_t end = pos;
        for (;;) {
            size_t spliced = sc_lexer_skip_splices(lx, end);
            if (spliced != end) {
                end = spliced;
                continue;
            }
            if (sc_lexer_at_end(lx, end)) {
                break;
            }
            if (sc_lexer_is_ident_continue(lx->data[end])) {
                if (joined_len < SC_LEXER_IDENT_JOIN_MAX) {
                    joined[joined_len] = lx->data[end];
                }
                ++joined_len;
                ++end;
            } else {
                break;
            }
        }
        uint16_t kind = SC_TOKEN_IDENTIFIER;
        if (joined_len <= SC_LEXER_IDENT_JOIN_MAX) {
            (void)sc_lexer_keyword_match(joined, joined_len, &kind);
        }
        sc_lexer_make_token(lx, out, kind, (uint64_t)start, end,
                            SC_TOKEN_FLAG_NONE);
        lx->position = end;
        lx->token_count++;
        return SC_OK;
#undef SC_LEXER_IDENT_JOIN_MAX
    }

    /* pp-number: digit start, or '.' followed by a digit. */
    if (sc_lexer_is_digit(c) ||
        (c == (unsigned char)'.' &&
         sc_lexer_is_digit(sc_lexer_peek_at(lx, pos + 1u)))) {
        bool is_error = false;
        size_t end = sc_lexer_scan_pp_number(lx, pos, out, &is_error);
        if (is_error) {
            sc_lexer_error_token(lx, out,
                                 "misplaced digit separator in number");
            out->offset = (uint64_t)start;
            out->length = (uint32_t)(end - start);
            out->file_id = lx->file_id;
        }
        lx->position = end;
        lx->token_count++;
        return SC_OK;
    }

    /* Punctuators, maximal munch. */
    {
        SC_Token punct;
        size_t end = sc_lexer_scan_punctuator(lx, pos, &punct);
        if (end != pos) {
            *out = punct;
            lx->position = end;
            lx->token_count++;
            return SC_OK;
        }
    }

    /* Non-ASCII or unsupported byte: one error token for the single
     * byte so recovery skips exactly the offending byte. */
    lx->position = pos + 1u;
    sc_lexer_error_token(lx, out, "unsupported source character");
    out->offset = (uint64_t)pos;
    out->length = 1u;
    out->file_id = lx->file_id;
    lx->token_count++;
    return SC_OK;
}

SC_Status sc_lexer_next(SC_Lexer *lexer, SC_Token *out)
{
    SC_LexerState *lx = (SC_LexerState *)lexer;
    if (lx == NULL || out == NULL || !sc_lexer_live) {
        return SC_INVALID_ARGUMENT;
    }
    sc_memset(out, 0, sizeof(*out));
    return sc_lexer_scan_impl(lx, out);
}

uint32_t sc_lexer_error_count(const SC_Lexer *lexer)
{
    const SC_LexerState *lx = (const SC_LexerState *)lexer;
    return (lx != NULL && sc_lexer_live) ? lx->error_count : 0u;
}

uint32_t sc_lexer_token_count(const SC_Lexer *lexer)
{
    const SC_LexerState *lx = (const SC_LexerState *)lexer;
    return (lx != NULL && sc_lexer_live) ? lx->token_count : 0u;
}

/* ---- kind predicates (token.h interface) ------------------------------- */

bool sc_token_is_keyword(uint16_t kind)
{
    /*
     * token.h: keywords KW_AUTO..KW_TYPEOF_UNQUAL enumerate 18..75
     * (58 keywords; KEYWORD_FIRST=17 puts AUTO at 18) and
     * PUNCT_FIRST is 96, so the ranges do not overlap.
     * Predicates follow actual enumerator values; the keyword check
     * therefore also returns true for kinds 64..75, which in this
     * enum are KW__DECIMAL128..KW__THREAD_LOCAL spellings, not
     * punctuators. The header comment ranges are not authoritative.
     */
    return kind > (uint16_t)SC_TOKEN_KEYWORD_FIRST &&
           kind <= (uint16_t)SC_TOKEN_KEYWORD_LAST;
}

bool sc_token_is_punctuator(uint16_t kind)
{
    return kind >= (uint16_t)SC_TOKEN_PUNCT_FIRST &&
           kind <= (uint16_t)SC_TOKEN_PUNCT_LAST;
}

/* ---- snapshot and resume (lexer.h suspend contract) --------------------- */

/*
 * Copies the active lexer state into *out. The snapshot is a plain
 * value: copying it does not create a second active lexer and the
 * caller keeps the mapping live while the snapshot is used. The handle
 * is validated but not dereferenced beyond that (single instance).
 */
SC_Status sc_lexer_snapshot(const SC_Lexer *lexer, SC_LexerSnapshot *out)
{
    const SC_LexerState *lx = (const SC_LexerState *)lexer;

    if (lx == NULL || out == NULL || !sc_lexer_live) {
        return SC_INVALID_ARGUMENT;
    }
    out->file_id = lx->file_id;
    out->data = lx->data;
    out->length = lx->length;
    out->position = lx->position;
    out->token_count = lx->token_count;
    out->error_count = lx->error_count;
    out->eof_emitted = lx->eof_emitted;
    out->line_pending = lx->line_pending;
    out->ws_pending = lx->ws_pending;
    return SC_OK;
}

/*
 * Makes a suspended state the active lexer again. The handle is
 * ignored (single instance); the snapshot must have come from
 * sc_lexer_snapshot and its mapping must still be live. Restoring
 * also re-activates the instance after sc_lexer_destroy, continuing
 * with the exact token and error counts recorded in the snapshot.
 */
SC_Status sc_lexer_resume(SC_Lexer *lexer, const SC_LexerSnapshot *snapshot)
{
    SC_LexerState *lx = (SC_LexerState *)lexer;

    if (lx == NULL || snapshot == NULL ||
        (snapshot->data == NULL && snapshot->length != 0u)) {
        return SC_INVALID_ARGUMENT;
    }
    lx->file_id = snapshot->file_id;
    lx->data = snapshot->data;
    lx->length = snapshot->length;
    lx->position = snapshot->position;
    lx->token_count = snapshot->token_count;
    lx->error_count = snapshot->error_count;
    lx->eof_emitted = snapshot->eof_emitted;
    lx->line_pending = snapshot->line_pending;
    lx->ws_pending = snapshot->ws_pending;
    sc_lexer_live = true;
    return SC_OK;
}
