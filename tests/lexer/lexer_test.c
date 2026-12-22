#include "lexer.h"
#include "lexer_kwtable.h"
#include "scstd/diagnostic.h"
#include "test_harness.h"
#include "token.h"

#include <stddef.h>

/*
 * Lexer scanning tests. Each test points SC_Bytes at an in-memory
 * C string literal, runs sc_lexer_next to exhaustion, and checks
 * kinds, offsets, lengths, and flags. Offsets are original-buffer
 * byte offsets (splices are skipped, not removed).
 *
 * The lexer instance is static inside lexer.c, so each test creates
 * a fresh lexer over fresh input; the diagnostic sink is a counting
 * sink so error tokens are verifiable without output noise.
 *
 * drain() and its helpers return 0 early when an assertion fails
 * inside them; the caller assertion on the returned count then
 * fails too, so the test still reports.
 *
 * Snapshot and resume coverage (the SC_LexerSnapshot contract):
 * snapshot is rejected while no instance is live, resume continues
 * the token stream from the saved position with exact kinds,
 * offsets, and counts, resume reactivates the instance after
 * sc_lexer_destroy, and the line_pending flag survives a snapshot,
 * destroy, resume cycle (a token that begins a logical line still
 * carries SC_TOKEN_FLAG_BOL).
 *
 * Note: <string.h> is not included because scstd/string.h shadows
 * it under -Iscstd; a local length/memset helper avoids libc
 * strlen/memset entirely.
 */

static uint32_t test_diag_errors;

static size_t test_strlen(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static void *test_memset(void *dst, int value, size_t size)
{
    unsigned char *bytes = (unsigned char *)dst;
    for (size_t i = 0u; i < size; ++i) {
        bytes[i] = (unsigned char)value;
    }
    return dst;
}

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    (void)location;
    (void)message;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        test_diag_errors++;
    }
}

/* Suite setup: route diagnostics to the counting sink. */
static void lexer_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

/* Scans the whole input, returning token count (0 on assert failure). */
static size_t drain(const char *text, SC_Token *first, size_t first_capacity)
{
    SC_Bytes input;
    input.data = text;
    input.length = test_strlen(text);
    SC_LexerInput lexer_input;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    SC_Lexer *lexer = sc_lexer_create(&lexer_input);
    if (lexer == NULL) {
        return 0u;
    }
    size_t count = 0u;
    for (;;) {
        SC_Token token;
        if (sc_lexer_next(lexer, &token) != SC_OK) {
            return 0u;
        }
        if (token.kind == SC_TOKEN_EOF) {
            break;
        }
        if (count < first_capacity) {
            first[count] = token;
        }
        ++count;
    }
    sc_lexer_destroy(lexer);
    return count;
}

/* Drains and asserts nothing errored. Returns 0 on assert failure. */
static size_t drain_clean(const char *text, SC_Token *first,
                          size_t first_capacity)
{
    uint32_t before = test_diag_errors;
    size_t count = drain(text, first, first_capacity);
    if (test_diag_errors != before) {
        sc_test_fail(__FILE__, __LINE__, "unexpected diagnostic emitted");
        return 0u;
    }
    return count;
}

/* Returns the single token of a one-token input (with EOF after). */
static SC_Token one_token(const char *text)
{
    SC_Token tokens[4];
    size_t count = drain_clean(text, tokens, 4u);
    if (count != 1u) {
        sc_test_fail_u64(__FILE__, __LINE__, "count", (uint64_t)count, 1u);
        tokens[0].kind = SC_TOKEN_ERROR;
    }
    return tokens[0];
}

/* ---- punctuators ------------------------------------------------------ */

static void punctuator_single(void)
{
    SC_Token t = one_token("[");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_LBRACKET);
    /* First token of the file carries the beginning-of-line flag. */
    SC_TEST_ASSERT(t.flags == SC_TOKEN_FLAG_BOL);
    SC_TEST_ASSERT_EQ_U64(t.offset, 0u);
    SC_TEST_ASSERT_EQ_U64(t.length, 1u);
}

static void punctuator_all_primary(void)
{
    /* Every primary punctuator spelling maps to its kind. */
    struct {
        const char *text;
        uint16_t kind;
    } cases[] = {
        { "[", SC_TOKEN_LBRACKET },   { "]", SC_TOKEN_RBRACKET },
        { "(", SC_TOKEN_LPAREN },      { ")", SC_TOKEN_RPAREN },
        { "{", SC_TOKEN_LBRACE },      { "}", SC_TOKEN_RBRACE },
        { ".", SC_TOKEN_PERIOD },      { "->", SC_TOKEN_ARROW },
        { "++", SC_TOKEN_PLUSPLUS },   { "--", SC_TOKEN_MINUSMINUS },
        { "&", SC_TOKEN_AMP },         { "*", SC_TOKEN_STAR },
        { "+", SC_TOKEN_PLUS },        { "-", SC_TOKEN_MINUS },
        { "~", SC_TOKEN_TILDE },       { "!", SC_TOKEN_BANG },
        { "/", SC_TOKEN_SLASH },       { "%", SC_TOKEN_PERCENT },
        { "<<", SC_TOKEN_LSHIFT },     { ">>", SC_TOKEN_RSHIFT },
        { "<", SC_TOKEN_LT },          { ">", SC_TOKEN_GT },
        { "<=", SC_TOKEN_LE },         { ">=", SC_TOKEN_GE },
        { "==", SC_TOKEN_EQ },         { "!=", SC_TOKEN_NE },
        { "^", SC_TOKEN_CARET },       { "|", SC_TOKEN_PIPE },
        { "&&", SC_TOKEN_ANDAND },     { "||", SC_TOKEN_OROR },
        { "?", SC_TOKEN_QUESTION },    { ":", SC_TOKEN_COLON },
        { ";", SC_TOKEN_SEMICOLON },   { "...", SC_TOKEN_ELLIPSIS },
        { "=", SC_TOKEN_ASSIGN },       { "*=", SC_TOKEN_MULEQ },
        { "/=", SC_TOKEN_DIVEQ },       { "%=", SC_TOKEN_MODEQ },
        { "+=", SC_TOKEN_ADDEQ },      { "-=", SC_TOKEN_SUBEQ },
        { "<<=", SC_TOKEN_LSHIFTEQ },  { ">>=", SC_TOKEN_RSHIFTEQ },
        { "&=", SC_TOKEN_ANDEQ },      { "^=", SC_TOKEN_CARETEQ },
        { "|=", SC_TOKEN_PIPEEQ },     { ",", SC_TOKEN_COMMA },
        { "#", SC_TOKEN_HASH },        { "##", SC_TOKEN_HASHHASH },
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token t = one_token(cases[i].text);
        SC_TEST_ASSERT(t.kind == cases[i].kind);
    }
}

static void punctuator_digraphs(void)
{
    struct {
        const char *text;
        uint16_t kind;
    } cases[] = {
        { "<:", SC_TOKEN_LBRACKET },  { ":>", SC_TOKEN_RBRACKET },
        { "<%", SC_TOKEN_LBRACE },    { "%>", SC_TOKEN_RBRACE },
        { "%:", SC_TOKEN_HASH },      { "%:%:", SC_TOKEN_HASHHASH },
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token t = one_token(cases[i].text);
        SC_TEST_ASSERT(t.kind == cases[i].kind);
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_DIGRAPH) != 0u);
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_PREFIXED) == 0u);
    }
}

static void punctuator_maximal_munch(void)
{
    /* >>= before >> before > */
    SC_Token t = one_token(">>=");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_RSHIFTEQ);
    t = one_token(">>");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_RSHIFT);
    t = one_token(">");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_GT);
    /* ... before . */
    t = one_token("...");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_ELLIPSIS);
    t = one_token(".");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_PERIOD);
    /* ## before # */
    t = one_token("##");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_HASHHASH);
    /* %:%: before %: before % */
    t = one_token("%:%:");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_HASHHASH);
    t = one_token("%:");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_HASH);
    /* >>= inside a longer stream still munches maximal */
    SC_Token tokens[8];
    size_t count = drain_clean("a>>=b", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_RSHIFTEQ);
    SC_TEST_ASSERT(tokens[2].kind == SC_TOKEN_IDENTIFIER);
}

/* ---- keywords --------------------------------------------------------- */

static void keywords_table_driven(void)
{
    /* Every spelling in the keyword table lexes to its kind. */
    for (size_t i = 0u; i < sc_keyword_table_count; ++i) {
        SC_Token t = one_token(sc_keyword_table[i].spelling);
        SC_TEST_ASSERT(t.kind == sc_keyword_table[i].kind);
        SC_TEST_ASSERT(sc_token_is_keyword(t.kind));
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_DIGRAPH) == 0u);
    }
}

static void keywords_are_not_identifiers(void)
{
    SC_Token t = one_token("while");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_KW_WHILE);
    SC_TEST_ASSERT(t.kind != SC_TOKEN_IDENTIFIER);
    t = one_token("whiled");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_IDENTIFIER);
    /* Retained underscore spellings stay keywords. */
    t = one_token("_Bool");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_KW__BOOL);
    t = one_token("_Static_assert");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_KW__STATIC_ASSERT);
    t = one_token("_Thread_local");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_KW__THREAD_LOCAL);
    /* An underscore keyword plus suffix is an identifier. */
    t = one_token("_Boolx");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_IDENTIFIER);
}

static void keyword_table_shape(void)
{
    /* The frozen token.h enum reserves keyword kinds between FIRST
     * and LAST; the table must cover every kind in that range. */
    bool seen[SC_TOKEN_KEYWORD_LAST + 1u];
    test_memset(seen, 0, sizeof(seen));
    for (size_t i = 0u; i < sc_keyword_table_count; ++i) {
        uint16_t kind = sc_keyword_table[i].kind;
        SC_TEST_ASSERT(kind > (uint16_t)SC_TOKEN_KEYWORD_FIRST);
        SC_TEST_ASSERT(kind <= (uint16_t)SC_TOKEN_KEYWORD_LAST);
        SC_TEST_ASSERT(!seen[kind]);
        seen[kind] = true;
    }
    for (int kind = SC_TOKEN_KEYWORD_FIRST + 1;
         kind <= SC_TOKEN_KEYWORD_LAST; ++kind) {
        SC_TEST_ASSERT(seen[kind]);
    }
}

/* ---- identifiers ------------------------------------------------------ */

static void identifiers_basic(void)
{
    SC_Token t = one_token("abcd");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(t.offset, 0u);
    SC_TEST_ASSERT_EQ_U64(t.length, 4u);
    SC_TEST_ASSERT_EQ_U64(t.value, 0u); /* wave 1: unused */
    t = one_token("_hidden9");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(t.length, 8u);
    t = one_token("A1_b2");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_IDENTIFIER);
}

static void identifiers_adjacent_via_comment(void)
{
    /* A comment between two letters separates identifiers. */
    SC_Token tokens[8];
    size_t count = drain_clean("a/**/b", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 1u);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[1].length, 1u);
    SC_TEST_ASSERT_EQ_U64(tokens[1].offset, 5u);
    /* int then x across a comment: two tokens. */
    count = drain_clean("int/**/x", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_KW_INT);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_IDENTIFIER);
}

static void identifiers_spliced(void)
{
    /* 'ab\\\ncd' splices into ONE identifier 'abcd'. Its byte span
     * covers the WHOLE original-buffer region INCLUDING the
     * backslash-newline pair (offsets are original-buffer offsets;
     * consumers that need the joined spelling re-read the span
     * skipping splices). */
    SC_Token tokens[4];
    size_t count = drain_clean("ab\\\ncd", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    /* original buffer: a b \ \n c d => 6 bytes, one logical token */
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 6u);
    SC_TEST_ASSERT_EQ_U64(tokens[0].offset, 0u);
    /* and the identifier continues to EOF */
}

/* ---- numbers ---------------------------------------------------------- */

static void pp_numbers_table(void)
{
    struct {
        const char *text;
        uint32_t length;
    } cases[] = {
        { "123", 3u },        { "0x1F", 4u },       { "0b101", 5u },
        { "0123", 4u },       { "1'000'000", 9u },  { "0xFF'FF", 7u },
        { "123u", 4u },       { "123ULL", 6u },     { "1.25f", 5u },
        { "1e10", 4u },       { "0x1.8p+2", 8u },   { "3.14e-5", 7u },
        { "0", 1u },          { "1.0", 3u },        { "0X1f", 4u },
        { "1e+10", 5u },      { "1.5L", 4u },       { ".5", 2u },
        { "0x1p-1", 6u },     { "42l", 3u },
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token t = one_token(cases[i].text);
        SC_TEST_ASSERT(t.kind == SC_TOKEN_PP_NUMBER);
        SC_TEST_ASSERT_EQ_U64(t.length, cases[i].length);
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_DIGRAPH) == 0u);
    }
}

static void pp_number_not_typed(void)
{
    /* The lexer must not type numbers; kind stays PP_NUMBER for
     * integer-looking and float-looking inputs alike. */
    SC_Token t = one_token("0xFF");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_PP_NUMBER);
    t = one_token("1.25");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_PP_NUMBER);
}

static void pp_number_boundary(void)
{
    /* A number stops at a non-pp-number character. */
    SC_Token tokens[8];
    size_t count = drain_clean("123+456", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 3u);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_PLUS);
    SC_TEST_ASSERT(tokens[2].kind == SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(tokens[2].offset, 4u);
    /* 'a' after a number: per the C23 pp-number grammar, a bare
     * trailing 'e' (no sign or digit following) is NOT part of the
     * number, so "1e" lexes as "1" plus identifier "e". */
    count = drain_clean("1e", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 1u);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_IDENTIFIER);
}

static void pp_number_bad_separator(void)
{
    /* Misplaced digit separators produce an error token + diagnostic. */
    SC_Token tokens[4];
    uint32_t before = test_diag_errors;
    size_t count = drain("1'234'", tokens, 4u);
    /* '1'234' : trailing quote not between digits -> error */
    SC_TEST_ASSERT(test_diag_errors > before);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_ERROR);
}

/* ---- char and string constants ---------------------------------------- */

static void char_constants_escapes(void)
{
    struct {
        const char *text;
        uint32_t length;
    } cases[] = {
        { "'a'", 3u },        { "'\\n'", 4u },      { "'\\t'", 4u },
        { "'\\\\'", 4u },     { "'\\''", 4u },      { "'\\\"'", 4u },
        { "'\\0'", 4u },      { "'\\a'", 4u },      { "'\\b'", 4u },
        { "'\\f'", 4u },      { "'\\r'", 4u },      { "'\\v'", 4u },
        { "'\\x41'", 6u },    { "'\\101'", 6u },    { "'\\7'", 4u },
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token t = one_token(cases[i].text);
        SC_TEST_ASSERT(t.kind == SC_TOKEN_CHAR_CONST);
        SC_TEST_ASSERT_EQ_U64(t.length, cases[i].length);
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_PREFIXED) == 0u);
    }
}

static void char_constants_multichar_error(void)
{
    SC_Token tokens[4];
    uint32_t before = test_diag_errors;
    size_t count = drain("'ab'", tokens, 4u);
    SC_TEST_ASSERT(test_diag_errors > before);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_ERROR);
}

static void char_constants_prefixed_unsupported(void)
{
    /* L'u'U'u8' char prefixes: scanned, flagged, diagnosed as
     * unsupported (u8 char prefix is invalid in C; others unsupported
     * in wave 1). */
    const char *cases[] = { "L'a'", "u'a'", "U'a'", "u8'a'" };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token tokens[4];
        uint32_t before = test_diag_errors;
        size_t count = drain(cases[i], tokens, 4u);
        SC_TEST_ASSERT(test_diag_errors > before);
        SC_TEST_ASSERT_EQ_U64(count, 1u);
        SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_ERROR ||
                       tokens[0].kind == SC_TOKEN_CHAR_CONST);
        SC_TEST_ASSERT((tokens[0].flags & SC_TOKEN_FLAG_PREFIXED) != 0u);
    }
}

static void char_constant_unterminated(void)
{
    SC_Token tokens[4];
    uint32_t before = test_diag_errors;
    size_t count = drain("'a", tokens, 4u);
    SC_TEST_ASSERT(test_diag_errors > before);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_ERROR);
}

static void string_constants(void)
{
    SC_Token t = one_token("\"\"");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(t.length, 2u);
    t = one_token("\"abc\"");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(t.length, 5u);
    /* Every escape form stays inside the string. */
    t = one_token("\"\\n\\t\\\\\\'\\\"\\0\\a\\b\\f\\r\\v\"");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
    t = one_token("\"\\x41\\101\\7\"");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
    /* Quote inside comment-in-string must not close the string. */
    t = one_token("\"/*\"");
    SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(t.length, 4u);
    /* Adjacent concatenation is not the lexer's job: two literals
     * produce two tokens. */
    SC_Token tokens[8];
    size_t count = drain_clean("\"a\" \"b\"", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_STRING_CONST);
}

static void string_constants_prefixed(void)
{
    const char *cases[] = { "u8\"a\"", "u\"a\"", "U\"a\"", "L\"a\"" };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SC_Token t = one_token(cases[i]);
        SC_TEST_ASSERT(t.kind == SC_TOKEN_STRING_CONST);
        SC_TEST_ASSERT((t.flags & SC_TOKEN_FLAG_PREFIXED) != 0u);
    }
}

static void string_constant_unterminated(void)
{
    SC_Token tokens[4];
    uint32_t before = test_diag_errors;
    size_t count = drain("\"abc", tokens, 4u);
    SC_TEST_ASSERT(test_diag_errors > before);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_ERROR);
}

/* ---- comments --------------------------------------------------------- */

static void comments_line(void)
{
    SC_Token tokens[4];
    size_t count = drain_clean("x // rest of line\ny", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[1].offset, 18u);
}

static void comments_block(void)
{
    SC_Token tokens[4];
    size_t count = drain_clean("x /* multi\nline */ y", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[1].offset, 19u);
}

static void comments_quote_inside(void)
{
    /* A quote inside a comment must not start a char constant. */
    SC_Token tokens[4];
    size_t count = drain_clean("// don't\nx", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    count = drain_clean("/* ' */x", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
}

static void comment_splice_continues_line_comment(void)
{
    /* A line ending in backslash continues a // comment onto the
     * next line; the token after is EOF, not an identifier. */
    SC_Token tokens[4];
    size_t count = drain_clean("code // comment\\\n still comment", tokens,
                               4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    /* 'code' alone; everything after the spliced comment is comment. */
}

static void comment_unterminated_block(void)
{
    SC_Token tokens[4];
    uint32_t before = test_diag_errors;
    size_t count = drain("x /* never closed", tokens, 4u);
    SC_TEST_ASSERT(test_diag_errors > before);
    /* The identifier plus the unterminated-comment error token. */
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_ERROR);
}

/* ---- newline normalization and splicing ------------------------------- */

static void newline_crlf_offsets_original(void)
{
    /* \r\n and \r count as newlines; offsets stay original-buffer. */
    SC_Token tokens[8];
    size_t count = drain_clean("a\r\nb\rc", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].offset, 0u);
    SC_TEST_ASSERT_EQ_U64(tokens[1].offset, 3u); /* after \r\n */
    SC_TEST_ASSERT_EQ_U64(tokens[2].offset, 5u); /* after \r */
}

static void splice_between_tokens(void)
{
    /* A splice in whitespace joins lines; tokens follow. */
    SC_Token tokens[8];
    size_t count = drain_clean("a\\\n b", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT_EQ_U64(tokens[1].offset, 4u);
}

/* Regression (review finding): phase 2 joins bytes BEFORE comment
 * recognition, so the second opener byte is the next LOGICAL byte.
 * "/\<NL>/" is a line comment; "/\<NL>* ... *" "/" is a block
 * comment. The old code looked at the immediate next byte and
 * missed both openers. */
static void splice_inside_comment_opener(void)
{
    /* "/\<NL>/ x" is logically "// x": the whole rest is comment. */
    SC_Token tokens[4];
    size_t count = drain_clean("/\\\n/ x", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 0u);

    /* "/\<NL>* c *" followed by "/" is logically a complete block
     * comment: just y follows. (Spelled apart so the C source of
     * this test itself stays a valid block comment.) */
    count = drain_clean("/\\\n* c *" "/y", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 1u);
}

/* Regression (review finding): maximal munch runs on LOGICAL bytes
 * after splicing: "=\<NL>=" is one == token, "+\<NL>+" is ++, and
 * "<\<NL>%" is the digraph <%. The byte span includes the splice
 * pair it covers (the honest original-buffer span). */
static void splice_inside_punctuator(void)
{
    SC_Token tokens[4];
    size_t count = drain_clean("=\\\n=", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_EQ);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 4u);

    count = drain_clean("+\\\n+", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_PLUSPLUS);

    count = drain_clean("<\\\n% x", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_LBRACE);
    SC_TEST_ASSERT((tokens[0].flags & SC_TOKEN_FLAG_DIGRAPH) != 0u);
}

/* Regression (review finding): keyword recognition uses the JOINED
 * spelling: "in\<NL>t" is the keyword int (kind must match a plain
 * "int" scan), while "ab\<NL>cd" stays an identifier whose byte
 * span includes the splice pair. */
static void splice_inside_identifier_keyword(void)
{
    SC_Token tokens[4];
    size_t count = drain_clean("in\\\nt", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);

    SC_Token plain[4];
    size_t plain_count = drain_clean("int", plain, 4u);
    SC_TEST_ASSERT_EQ_U64(plain_count, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)tokens[0].kind,
                          (uint64_t)plain[0].kind);
    SC_TEST_ASSERT(tokens[0].kind != SC_TOKEN_IDENTIFIER);

    count = drain_clean("ab\\\ncd", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(tokens[0].length, 6u);
}

/* Beginning-of-logical-line flag: set on the first token of the
 * file and on the first token after a newline; a backslash-newline
 * splice joins two physical lines into one logical line, so it must
 * NOT confer the flag (the preprocessor depends on this to detect
 * directives per C23 6.10: "#" is a directive only as the first
 * token of a logical line). */
static void beginning_of_line_flag(void)
{
    SC_Token tokens[8];
    size_t count = drain_clean("a b\nc\nd\\\ne", tokens, 8u);
    /* d\<NL>e is ONE identifier (spliced), so 4 logical tokens. */
    SC_TEST_ASSERT_EQ_U64(count, 4u);
    SC_TEST_ASSERT((tokens[0].flags & SC_TOKEN_FLAG_BOL) != 0u);
    SC_TEST_ASSERT((tokens[1].flags & SC_TOKEN_FLAG_BOL) == 0u);
    SC_TEST_ASSERT((tokens[2].flags & SC_TOKEN_FLAG_BOL) != 0u);
    SC_TEST_ASSERT((tokens[3].flags & SC_TOKEN_FLAG_BOL) != 0u);

    /* "#": at start of a line it is a directive introducer; after a
     * splice it is NOT a new logical line. */
    count = drain_clean("# \\\n # x", tokens, 8u);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT((tokens[0].flags & SC_TOKEN_FLAG_BOL) != 0u);
    SC_TEST_ASSERT((tokens[1].flags & SC_TOKEN_FLAG_BOL) == 0u);
    SC_TEST_ASSERT((tokens[2].flags & SC_TOKEN_FLAG_BOL) == 0u);
}

static void eof_once_then_repeat(void)
{
    const char *text = "x";
    SC_Bytes input;
    input.data = text;
    input.length = test_strlen(text);
    SC_LexerInput lexer_input;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    SC_Lexer *lexer = sc_lexer_create(&lexer_input);
    SC_Token token;
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT(token.kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT(token.kind == SC_TOKEN_EOF);
    /* Repeated calls keep returning EOF. */
    for (int i = 0; i < 3; ++i) {
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        SC_TEST_ASSERT(token.kind == SC_TOKEN_EOF);
    }
    sc_lexer_destroy(lexer);
}

static void eof_empty_input(void)
{
    SC_Token tokens[4];
    size_t count = drain_clean("", tokens, 4u);
    SC_TEST_ASSERT_EQ_U64(count, 0u);
}

/* ---- errors ----------------------------------------------------------- */

static void error_bad_char(void)
{
    /* A byte outside the ASCII profile becomes one error token. */
    SC_Token tokens[8];
    uint32_t before = test_diag_errors;
    size_t count = drain("a \xC3\xA9 b", tokens, 8u);
    SC_TEST_ASSERT(test_diag_errors >= before + 2u);
    SC_TEST_ASSERT_EQ_U64(count, 4u);
    /* a, err(\xC3), err(\xA9), b */
    SC_TEST_ASSERT(tokens[0].kind == SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(tokens[1].kind == SC_TOKEN_ERROR);
    SC_TEST_ASSERT_EQ_U64(tokens[1].length, 1u);
    SC_TEST_ASSERT(tokens[2].kind == SC_TOKEN_ERROR);
    SC_TEST_ASSERT(tokens[3].kind == SC_TOKEN_IDENTIFIER);
}

static void lexer_counts(void)
{
    const char *text = "int x;";
    SC_Bytes input;
    input.data = text;
    input.length = test_strlen(text);
    SC_LexerInput lexer_input;
    lexer_input.file_id = 7u;
    lexer_input.input = &input;
    SC_Lexer *lexer = sc_lexer_create(&lexer_input);
    SC_Token token;
    size_t count = 0u;
    for (;;) {
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        SC_TEST_ASSERT(token.file_id == 7u);
        if (token.kind == SC_TOKEN_EOF) {
            break;
        }
        ++count;
    }
    SC_TEST_ASSERT_EQ_U64(sc_lexer_token_count(lexer), count + 1u);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_error_count(lexer), 0u);
    sc_lexer_destroy(lexer);
}

static void lexer_null_arguments(void)
{
    SC_TEST_ASSERT(sc_lexer_create(NULL) == NULL);
    SC_Status status = sc_lexer_next(NULL, NULL);
    SC_TEST_ASSERT(status != SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_error_count(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_token_count(NULL), 0u);
}

/* ---- snapshot and resume ------------------------------------------------ */

/* After sc_lexer_destroy no instance is live: sc_lexer_snapshot
 * must refuse with SC_INVALID_ARGUMENT. */
static void snapshot_rejected_when_not_live(void)
{
    const char *text = "x";
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_LexerSnapshot snapshot;

    input.data = text;
    input.length = test_strlen(text);
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    sc_lexer_destroy(lexer);
    SC_TEST_ASSERT(sc_lexer_snapshot(lexer, &snapshot) ==
                   SC_INVALID_ARGUMENT);
}

/* Lex 3 of the 10 tokens, snapshot, lex 2 more, resume: the stream
 * continues from the saved position with exact kinds, offsets,
 * lengths, values, and flags, and the token and error counts equal
 * a single pass over the whole input. */
static void snapshot_resume_continuity(void)
{
    const char *text = "a+b-c*d/e;"; /* exactly 10 tokens */
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_LexerSnapshot snapshot;
    SC_Token token;
    SC_Token resumed[8];
    SC_Token whole[11];
    uint32_t resumed_tokens;
    uint32_t whole_tokens;
    size_t i;

    input.data = text;
    input.length = test_strlen(text);
    lexer_input.file_id = 5u;
    lexer_input.input = &input;

    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    for (i = 0u; i < 3u; ++i) {
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    }
    SC_TEST_ASSERT(sc_lexer_snapshot(lexer, &snapshot) == SC_OK);
    for (i = 0u; i < 2u; ++i) { /* pulled past the snapshot on purpose */
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    }
    SC_TEST_ASSERT(sc_lexer_resume(lexer, &snapshot) == SC_OK);
    for (i = 0u; i < 8u; ++i) { /* the 7 remaining tokens plus EOF */
        SC_TEST_ASSERT(sc_lexer_next(lexer, &resumed[i]) == SC_OK);
    }
    resumed_tokens = sc_lexer_token_count(lexer);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_error_count(lexer), 0u);
    sc_lexer_destroy(lexer);

    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    for (i = 0u; i < 11u; ++i) { /* the whole stream in one pass */
        SC_TEST_ASSERT(sc_lexer_next(lexer, &whole[i]) == SC_OK);
    }
    whole_tokens = sc_lexer_token_count(lexer);
    sc_lexer_destroy(lexer);

    for (i = 0u; i < 8u; ++i) {
        SC_TEST_ASSERT_EQ_U64(resumed[i].kind, whole[3u + i].kind);
        SC_TEST_ASSERT_EQ_U64(resumed[i].offset, whole[3u + i].offset);
        SC_TEST_ASSERT_EQ_U64(resumed[i].length, whole[3u + i].length);
        SC_TEST_ASSERT_EQ_U64(resumed[i].value, whole[3u + i].value);
        SC_TEST_ASSERT_EQ_U64(resumed[i].flags, whole[3u + i].flags);
        SC_TEST_ASSERT_EQ_U64(resumed[i].file_id, whole[3u + i].file_id);
    }
    SC_TEST_ASSERT_EQ_U64(resumed[7].kind, SC_TOKEN_EOF);
    SC_TEST_ASSERT_EQ_U64(whole[10].kind, SC_TOKEN_EOF);
    SC_TEST_ASSERT_EQ_U64(resumed_tokens, whole_tokens);
    SC_TEST_ASSERT_EQ_U64(resumed_tokens, 11u);
}

/* sc_lexer_resume reactivates the single instance after
 * sc_lexer_destroy and continues with the exact recorded counts. */
static void resume_after_destroy_reactivates(void)
{
    const char *text = "a b;c";
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_LexerSnapshot snapshot;
    SC_Token token;

    input.data = text;
    input.length = test_strlen(text);
    lexer_input.file_id = 2u;
    lexer_input.input = &input;

    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_IDENTIFIER); /* a */
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_IDENTIFIER); /* b */
    SC_TEST_ASSERT(sc_lexer_snapshot(lexer, &snapshot) == SC_OK);
    sc_lexer_destroy(lexer);
    /* The destroyed instance is not live: pulls are refused. */
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) != SC_OK);
    /* Resume reactivates the instance with the snapshot state. */
    SC_TEST_ASSERT(sc_lexer_resume(lexer, &snapshot) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_token_count(lexer),
                          snapshot.token_count);
    SC_TEST_ASSERT_EQ_U64(sc_lexer_error_count(lexer),
                          snapshot.error_count);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_SEMICOLON);
    SC_TEST_ASSERT_EQ_U64(token.offset, 3u);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_IDENTIFIER); /* c */
    SC_TEST_ASSERT_EQ_U64(token.offset, 4u);
    sc_lexer_destroy(lexer);
}

/* The line_pending flag of a snapshot survives destroy and resume.
 * A newline crossed before an unterminated block comment leaves the
 * flag set (the error token never consumes it), so the EOF token
 * after the resume must carry SC_TOKEN_FLAG_BOL; the ordinary mid
 * stream case keeps the BOL flag on the next real token too. */
static void resume_bol_flag_preserved(void)
{
    const char *text = "a\nb\nc";
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_LexerSnapshot snapshot;
    SC_Token token;

    input.data = text;
    input.length = test_strlen(text);
    lexer_input.file_id = 3u;
    lexer_input.input = &input;

    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK); /* a */
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK); /* b */
    SC_TEST_ASSERT(sc_lexer_snapshot(lexer, &snapshot) == SC_OK);
    sc_lexer_destroy(lexer);
    SC_TEST_ASSERT(sc_lexer_resume(lexer, &snapshot) == SC_OK);
    SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK); /* c */
    SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(token.offset, 4u);
    SC_TEST_ASSERT((token.flags & SC_TOKEN_FLAG_BOL) != 0u);
    sc_lexer_destroy(lexer);

    /* line_pending TRUE inside the snapshot: the next token after
     * the resume is the EOF, and it must carry the BOL flag. */
    {
        const char *bad = "x\n/* never closed";
        uint32_t before = test_diag_errors;

        input.data = bad;
        input.length = test_strlen(bad);
        lexer = sc_lexer_create(&lexer_input);
        SC_TEST_ASSERT(lexer != NULL);
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK); /* x */
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_ERROR);
        SC_TEST_ASSERT_EQ_U64(test_diag_errors, before + 1u);
        SC_TEST_ASSERT(sc_lexer_snapshot(lexer, &snapshot) == SC_OK);
        sc_lexer_destroy(lexer);
        SC_TEST_ASSERT(sc_lexer_resume(lexer, &snapshot) == SC_OK);
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(token.kind, SC_TOKEN_EOF);
        SC_TEST_ASSERT((token.flags & SC_TOKEN_FLAG_BOL) != 0u);
        sc_lexer_destroy(lexer);
    }
}

/* ---- suite ------------------------------------------------------------ */

const SC_Test sc_lexer_test_table[] = {
    { "lexer/suite_setup", lexer_suite_setup },
    { "lexer/punctuator_single", punctuator_single },
    { "lexer/punctuator_all_primary", punctuator_all_primary },
    { "lexer/punctuator_digraphs", punctuator_digraphs },
    { "lexer/punctuator_maximal_munch", punctuator_maximal_munch },
    { "lexer/keywords_table_driven", keywords_table_driven },
    { "lexer/keywords_are_not_identifiers",
      keywords_are_not_identifiers },
    { "lexer/keyword_table_shape", keyword_table_shape },
    { "lexer/identifiers_basic", identifiers_basic },
    { "lexer/identifiers_adjacent_via_comment",
      identifiers_adjacent_via_comment },
    { "lexer/identifiers_spliced", identifiers_spliced },
    { "lexer/pp_numbers_table", pp_numbers_table },
    { "lexer/pp_number_not_typed", pp_number_not_typed },
    { "lexer/pp_number_boundary", pp_number_boundary },
    { "lexer/pp_number_bad_separator", pp_number_bad_separator },
    { "lexer/char_constants_escapes", char_constants_escapes },
    { "lexer/char_constants_multichar_error",
      char_constants_multichar_error },
    { "lexer/char_constants_prefixed_unsupported",
      char_constants_prefixed_unsupported },
    { "lexer/char_constant_unterminated", char_constant_unterminated },
    { "lexer/string_constants", string_constants },
    { "lexer/string_constants_prefixed", string_constants_prefixed },
    { "lexer/string_constant_unterminated",
      string_constant_unterminated },
    { "lexer/comments_line", comments_line },
    { "lexer/comments_block", comments_block },
    { "lexer/comments_quote_inside", comments_quote_inside },
    { "lexer/comment_splice_continues_line_comment",
      comment_splice_continues_line_comment },
    { "lexer/comment_unterminated_block", comment_unterminated_block },
    { "lexer/newline_crlf_offsets_original", newline_crlf_offsets_original },
    { "lexer/splice_between_tokens", splice_between_tokens },
    { "lexer/splice_inside_comment_opener", splice_inside_comment_opener },
    { "lexer/splice_inside_punctuator", splice_inside_punctuator },
    { "lexer/splice_inside_identifier_keyword",
      splice_inside_identifier_keyword },
    { "lexer/beginning_of_line_flag", beginning_of_line_flag },
    { "lexer/eof_once_then_repeat", eof_once_then_repeat },
    { "lexer/eof_empty_input", eof_empty_input },
    { "lexer/error_bad_char", error_bad_char },
    { "lexer/counts", lexer_counts },
    { "lexer/null_arguments", lexer_null_arguments },
    { "lexer/snapshot_rejected_when_not_live",
      snapshot_rejected_when_not_live },
    { "lexer/snapshot_resume_continuity", snapshot_resume_continuity },
    { "lexer/resume_after_destroy_reactivates",
      resume_after_destroy_reactivates },
    { "lexer/resume_bol_flag_preserved", resume_bol_flag_preserved },
};

const size_t sc_lexer_test_table_count =
    sizeof(sc_lexer_test_table) / sizeof(sc_lexer_test_table[0]);
