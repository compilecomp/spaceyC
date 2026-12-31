#include "interner.h"
#include "lexer.h"
#include "macro.h"
#include "scstd/base.h"
#include "scstd/diagnostic.h"
#include "scstd/string.h"
#include "test_harness.h"
#include "token.h"

#include <stddef.h>
/*
 * Macro table and expansion engine tests (macro.h contract,
 * C23 6.10). Input flows through a memory token source feeding
 * literal token arrays (brief requirement), built with the real
 * wave 1 lexer; identifiers carry interner ids (brief rule 9) so
 * the engine exercises the same path the preprocessor core uses.
 *
 * Pieces:
 *   - mem_source_pull: token source callback over a fixed array;
 *     the array's final EOF token repeats forever.
 *   - mem_spell: spelling resolver slicing the source text at
 *     (offset, length) like the core over a live mapping.
 *   - mem_relex: re-lexes a joined ## spelling through the lexer.
 *
 * define_from_text() feeds a directive body through
 * sc_macro_define_from_stream; expand_begin() plus expand_drain()
 * drain sc_macro_expand_next to EOF and record the token kinds plus
 * the resolved spellings for checking. Tests assert spellings by
 * resolving output identifiers through the interner and other
 * kinds through the macro spelling arena of the live table.
 *
 * Caps (documented test bounds): the memory token source holds at
 * most MEM_MAX_TOKENS 64 tokens, expand_drain caps the recorded
 * expansion output at TEST_MAX_OUTPUT 32 tokens, the relex capture
 * buffer holds 128 bytes, and the define driver accepts at most 8
 * parameters. The wave 3 spelling tests add a second relex capture
 * buffer (8192 bytes) whose callback lexes the joined slice in
 * place (macro.h keeps the join bytes alive for the duration of
 * the call), so the 128 byte limit stays local to mem_relex.
 */

static uint32_t test_diag_errors;
static SC_Interner *test_interner; /* set by each test after create */

/*
 * Last diagnostic message capture (bounded copy, the same pattern
 * as the preprocessor suite): the sink may hand out a borrowed view,
 * so the bytes are copied before the call returns and substring
 * assertions never depend on the emitter's buffer.
 */
#define TEST_MSG_MAX 128u

static char test_last_message[TEST_MSG_MAX];
static size_t test_last_message_len;

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    (void)location;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        size_t i;
        size_t n = message.length;

        test_diag_errors++;
        if (n > TEST_MSG_MAX) {
            n = TEST_MSG_MAX;
        }
        for (i = 0u; i < n; ++i) {
            test_last_message[i] = message.data[i];
        }
        test_last_message_len = n;
    }
}

/* True when the last captured diagnostic message contains the text. */
static bool test_last_message_contains(const char *needle)
{
    size_t needle_len = 0u;
    size_t i;

    while (needle[needle_len] != '\0') {
        ++needle_len;
    }
    if (needle_len == 0u) {
        return true;
    }
    if (needle_len > test_last_message_len) {
        return false;
    }
    for (i = 0u; i + needle_len <= test_last_message_len; ++i) {
        size_t j;
        bool same = true;

        for (j = 0u; j < needle_len; ++j) {
            if (test_last_message[i + j] != needle[j]) {
                same = false;
                break;
            }
        }
        if (same) {
            return true;
        }
    }
    return false;
}

static void macro_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
    test_last_message_len = 0u;
}

/* ---- memory token source ------------------------------------------------- */

#define MEM_MAX_TOKENS 64u

typedef struct {
    SC_Token tokens[MEM_MAX_TOKENS];
    size_t count;
    size_t cursor;
    const char *text; /* backing text for the spelling resolver */
} MemSource;

static SC_Token mem_eof_token(void)
{
    SC_Token eof;
    eof.kind = SC_TOKEN_EOF;
    eof.flags = SC_TOKEN_FLAG_NONE;
    eof.value = 0u;
    eof.offset = 0u;
    eof.length = 0u;
    eof.file_id = 1u;
    return eof;
}

static SC_Status mem_source_pull(void *user, SC_Token *out)
{
    MemSource *mem = (MemSource *)user;

    if (mem->cursor >= mem->count || mem->cursor >= MEM_MAX_TOKENS) {
        *out = mem_eof_token();
        return SC_OK;
    }
    *out = mem->tokens[mem->cursor];
    if (mem->tokens[mem->cursor].kind != SC_TOKEN_EOF) {
        mem->cursor++;
    } else {
        mem->cursor = MEM_MAX_TOKENS; /* EOF repeats: freeze */
    }
    return SC_OK;
}

static SC_String mem_spell(void *user, const SC_Token *token)
{
    MemSource *mem = (MemSource *)user;
    SC_String out;

    out.data = mem->text + token->offset;
    out.length = token->length;
    return out;
}

/*
 * Relex capture: mem_relex records the last joined spelling it was
 * asked to re-lex so paste tests assert the exact pasted bytes.
 */
static char capture_buf[128];
static size_t capture_len;
static bool capture_valid;

static void capture_reset(void)
{
    capture_valid = false;
    capture_len = 0u;
}

/* Re-lex callback: lexes the joined spelling to ONE token. The
 * engine contract allows SC_OK + SC_TOKEN_ERROR (or a non SC_OK
 * status) to signal an invalid paste. */
static SC_Status mem_relex(void *user, SC_String spelling, SC_Token *out)
{
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Token first;
    SC_Token second;
    char buffer[128];
    size_t i;

    (void)user;
    if (spelling.length >= sizeof(buffer)) {
        out->kind = SC_TOKEN_ERROR;
        out->flags = SC_TOKEN_FLAG_NONE;
        return SC_OK;
    }
    for (i = 0u; i < spelling.length; ++i) {
        buffer[i] = spelling.data[i];
    }
    buffer[spelling.length] = '\0';
    capture_len = spelling.length;
    for (i = 0u; i < spelling.length && i < sizeof(capture_buf); ++i) {
        capture_buf[i] = spelling.data[i];
    }
    capture_valid = true;

    input.data = buffer;
    input.length = spelling.length;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    lexer = sc_lexer_create(&lexer_input);
    if (lexer == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (sc_lexer_next(lexer, &first) != SC_OK) {
        sc_lexer_destroy(lexer);
        out->kind = SC_TOKEN_ERROR;
        out->flags = SC_TOKEN_FLAG_NONE;
        return SC_OK;
    }
    if (first.kind == SC_TOKEN_EOF) {
        *out = first;
        sc_lexer_destroy(lexer);
        return SC_OK;
    }
    if (sc_lexer_next(lexer, &second) != SC_OK) {
        sc_lexer_destroy(lexer);
        out->kind = SC_TOKEN_ERROR;
        out->flags = SC_TOKEN_FLAG_NONE;
        return SC_OK;
    }
    sc_lexer_destroy(lexer);
    if (second.kind != SC_TOKEN_EOF) {
        /* Multiple tokens: an invalid paste per C23. */
        out->kind = SC_TOKEN_ERROR;
        out->flags = SC_TOKEN_FLAG_NONE;
        return SC_OK;
    }
    if (first.kind == SC_TOKEN_IDENTIFIER) {
        SC_String view;
        uint32_t id = 0u;
        view.data = buffer + first.offset;
        view.length = first.length;
        if (sc_interner_intern(test_interner, view, &id) != SC_OK) {
            return SC_OUT_OF_MEMORY;
        }
        first.value = id;
    }
    *out = first;
    return SC_OK;
}

/* Builds a MemSource from text with the real lexer; identifiers
 * are interned and their ids stored in token.value (rule 9). */
static void mem_text(MemSource *mem, const char *text)
{
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Token token;
    size_t count = 0u;
    size_t text_len = 0u;

    while (text[text_len] != '\0') {
        ++text_len;
    }

    mem->text = text;
    mem->count = 0u;
    mem->cursor = 0u;

    input.data = text;
    input.length = text_len;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    lexer = sc_lexer_create(&lexer_input);
    SC_TEST_ASSERT(lexer != NULL);
    for (;;) {
        SC_TEST_ASSERT(sc_lexer_next(lexer, &token) == SC_OK);
        if (token.kind == SC_TOKEN_EOF) {
            break;
        }
        SC_TEST_ASSERT(count + 1u < MEM_MAX_TOKENS);
        if (token.kind == SC_TOKEN_IDENTIFIER) {
            SC_String spelling;
            uint32_t id = 0u;
            spelling.data = text + token.offset;
            spelling.length = token.length;
            SC_TEST_ASSERT(sc_interner_intern(test_interner, spelling,
                                              &id) == SC_OK);
            token.value = id;
        }
        mem->tokens[count++] = token;
    }
    mem->tokens[count] = mem_eof_token();
    mem->count = count + 1u;
    sc_lexer_destroy(lexer);
}

/*
 * Defines a macro whose directive text is "NAME body" or
 * "NAME(p,q,..) body". Parameters are interned by this driver (the
 * core does the same before calling the engine). Function likeness
 * follows the '(' immediately after the name per C23.
 */
static SC_Status define_from_text(SC_MacroTable *table, const char *text)
{
    MemSource mem;
    SC_Token name_tok;
    uint32_t params[8];
    uint32_t param_count = 0u;
    bool function_like = false;
    SC_Token terminator;
    size_t pos = 0u;
    SC_String name;
    MemSource body;
    size_t i;
    size_t n = 0u;

    mem_text(&mem, text);

    name_tok = mem.tokens[0];
    if (name_tok.kind != SC_TOKEN_IDENTIFIER) {
        return SC_INVALID_ARGUMENT;
    }
    name.data = text + name_tok.offset;
    name.length = name_tok.length;

    if (mem.count > 1u && mem.tokens[1].kind == SC_TOKEN_LPAREN) {
        function_like = true;
        i = 2u;
        while (i < mem.count && mem.tokens[i].kind != SC_TOKEN_RPAREN) {
            if (mem.tokens[i].kind != SC_TOKEN_IDENTIFIER ||
                param_count >= 8u) {
                return SC_INVALID_ARGUMENT;
            }
            params[param_count++] = (uint32_t)mem.tokens[i].value;
            ++i;
            if (i < mem.count && mem.tokens[i].kind == SC_TOKEN_COMMA) {
                ++i;
            }
        }
        if (i >= mem.count) {
            return SC_INVALID_ARGUMENT; /* no ')' */
        }
        pos = i + 1u;
    } else {
        pos = 1u;
    }

    body.text = mem.text;
    for (i = pos; i + 2u < MEM_MAX_TOKENS && i < mem.count; ++i) {
        body.tokens[n++] = mem.tokens[i];
    }
    {
        SC_Token bol;
        bol = mem_eof_token();
        bol.kind = SC_TOKEN_IDENTIFIER;
        bol.flags = SC_TOKEN_FLAG_BOL;
        bol.value = 0u;
        body.tokens[n++] = bol;
        body.tokens[n++] = mem_eof_token();
    }
    body.count = n;
    body.cursor = 0u;

    return sc_macro_define_from_stream(
        table, name, function_like, param_count != 0u ? params : NULL,
        param_count, mem_source_pull, &body, mem_spell, &body, &terminator);
}

/* ---- shared define/expand drivers ---------------------------------------- */

#define TEST_MAX_OUTPUT 32u

/*
 * Expansion driver state: the memory source must outlive the
 * expander instance (static inside macro.c), so it lives here as a
 * file static bound at expand_create time.
 */
static MemSource driver_mem;

typedef struct {
    SC_Token tokens[TEST_MAX_OUTPUT];
    size_t count;
    SC_String spellings[TEST_MAX_OUTPUT]; /* resolved per token */
} ExpansionResult;

/* The expander's source user pointer is the static driver_mem. */
static SC_MacroExpander *expand_begin(const char *text,
                                      SC_MacroTable *table)
{
    mem_text(&driver_mem, text);
    return sc_macro_expand_create(table, mem_source_pull, &driver_mem,
                                  mem_spell, &driver_mem, mem_relex, NULL);
}

/*
 * Resolves the spelling of one OUTPUT token. Identifiers resolve
 * through the interner (value holds the id). Source tokens slice
 * the driver text. Macro owned non identifier tokens resolve
 * through the macro spelling arena: the engine hands (offset,
 * length) against the arena; the table arena base is reachable in
 * the TEST via the recorded copy offsets of the LAST define (the
 * test stores the base by interning a known spelling once). To
 * stay inside the public contract the test resolves these tokens
 * by LOOKING UP the interner: stringize and paste tests verify
 * bytes through the relex capture path instead, so this resolver
 * only needs identifiers and source slices.
 */
static SC_String output_spelling(SC_MacroTable *table,
                                 const SC_Token *token)
{
    SC_String out;

    (void)table;
    if (token->kind == SC_TOKEN_IDENTIFIER && token->value != 0u) {
        return sc_interner_spelling(test_interner, (uint32_t)token->value);
    }
    out.data = driver_mem.text + token->offset;
    out.length = token->length;
    return out;
}

/* Drains the expander to EOF; returns the token count (0 also on
 * assertion failure inside). */
static size_t expand_drain(SC_MacroExpander *ex, ExpansionResult *result)
{
    size_t count = 0u;

    result->count = 0u;
    for (;;) {
        SC_Token out;
        SC_Status status = sc_macro_expand_next(ex, &out);
        if (status != SC_OK) {
            /* Errors already diagnosed; record the error token and
             * keep draining until EOF so recovery is observable. */
            if (status != SC_ERROR) {
                return 0u;
            }
        }
        if (out.kind == SC_TOKEN_EOF) {
            break;
        }
        if (count >= TEST_MAX_OUTPUT) {
            sc_test_fail(__FILE__, __LINE__, "expansion output too long");
            return 0u;
        }
        result->tokens[count] = out;
        result->spellings[count] = output_spelling(NULL, &out);
        ++count;
        if (status == SC_ERROR) {
            break; /* error token recorded; stop this drain */
        }
    }
    result->count = count;
    return count;
}

/* ---- macro table ---------------------------------------------------------- */

static void table_create_and_counts(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 0u);
    SC_TEST_ASSERT(sc_macro_lookup(table, 12345u) == NULL);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void define_object_like_lookup(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t id = 0u;
    const SC_MacroRecord *record;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ONE 1") == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 1u);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "ONE", 3u },
                                      &id) == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(!record->function_like);
    SC_TEST_ASSERT(!record->variadic);
    SC_TEST_ASSERT_EQ_U64(record->param_count, 0u);
    SC_TEST_ASSERT_EQ_U64(record->body_count, 1u);
    SC_TEST_ASSERT_EQ_U64(record->body[0].kind, SC_TOKEN_PP_NUMBER);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void define_function_like_params(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t id = 0u;
    const SC_MacroRecord *record;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ADD(x,y) x + y") == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "ADD", 3u },
                                      &id) == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(record->function_like);
    SC_TEST_ASSERT(!record->variadic);
    SC_TEST_ASSERT_EQ_U64(record->param_count, 2u);
    SC_TEST_ASSERT_EQ_U64(record->body_count, 3u);
    /* Body: x + y with param indexes 0, none, 1. */
    SC_TEST_ASSERT_EQ_U64(record->body[0].param_index, 0);
    SC_TEST_ASSERT_EQ_U64(record->body[2].param_index, 1);
    SC_TEST_ASSERT_EQ_U64(record->body[1].param_index,
                          (uint64_t)SC_MACRO_NO_PARAM);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void redefine_identical_ok(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "M 1 + 2") == SC_OK);
    errors_before = test_diag_errors;
    /* Same tokens, different whitespace: identical per C23. */
    SC_TEST_ASSERT(define_from_text(table, "M 1  +   2") == SC_OK);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, errors_before);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 1u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void redefine_different_error(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t errors_before;
    uint32_t id = 0u;
    const SC_MacroRecord *record;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "M 1") == SC_OK);
    errors_before = test_diag_errors;
    SC_TEST_ASSERT(define_from_text(table, "M 2") != SC_OK);
    SC_TEST_ASSERT(test_diag_errors > errors_before);
    /* The ORIGINAL definition is kept. */
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "M", 1u },
                                      &id) == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->body_count, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 1u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/*
 * Wave 4 fuzz finding (custom23, pp_undef_redefine template): after
 * #undef, a same-name #define served the DEAD record's body. Root
 * cause: sc_macro_lookup used the map ENTRY index as the record
 * index; sc_map_insert's tombstone-reuse path re associates an old
 * entry with the new key, so the entry index stopped tracking the
 * record array. Fixed with sc_map_get (value lookup). This test
 * fails against the pre-fix code and pins the fix.
 */
static void undef_then_redefine_serves_new_body(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t id = 0u;
    const SC_MacroRecord *record = NULL;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "V 4") == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "V", 1u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT(sc_macro_undef(table, id) == SC_OK);
    /* The redefinition is a FRESH definition (the name was removed);
     * it must not trip the identical-redefinition rule. */
    SC_TEST_ASSERT(define_from_text(table, "V 17") == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)record->body_count, 1u);
    {
        const SC_MacroToken *token = &record->body[0];

        SC_TEST_ASSERT(token->kind == (uint16_t)SC_TOKEN_PP_NUMBER);
        SC_TEST_ASSERT_EQ_U64((uint64_t)token->length, 2u);
    }
    /* And a second undef removes the new binding. */
    SC_TEST_ASSERT(sc_macro_undef(table, id) == SC_OK);
    SC_TEST_ASSERT(sc_macro_lookup(table, id) == NULL);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/*
 * Wave 4 corpus verification finding: an object-like body containing
 * ## was pushed RAW, so `#define G a ## b` emitted the unglued
 * "a ## b" where C23 6.10.5.3 pastes in EVERY replacement list (GCC
 * emits "ab"). Both expansion sites (frame span and source stream)
 * now substitute object-like bodies that contain ##. The stored
 * record keeps its three tokens (pasting is expansion-time work);
 * the -E stream behavior is pinned by the preprocessor suite.
 */
static void object_like_body_pastes(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t id = 0u;
    const SC_MacroRecord *record = NULL;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "GLUE a ## b") == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "GLUE", 4u },
                                      &id) == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT(!record->function_like);
    SC_TEST_ASSERT_EQ_U64((uint64_t)record->body_count, 3u);
    SC_TEST_ASSERT(record->body[1].kind ==
                   (uint16_t)SC_TOKEN_HASHHASH);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/*
 * Wave 4 fuzz finding (C23 6.10.5.1p4): the stringize spacing of a
 * substituted parameter series must take the BODY position's leading
 * whitespace context, not the expansion's own. This table-level test
 * pins only that the definition stores; the BYTE-EXACT spacing is
 * pinned by preprocessor_test.c's
 * stringize_preserves_source_spacing_e_stream (the -E drain) and by
 * the regression corpus manifest regression_pp_stringize_spacing.
 */
static void stringize_spelling_preserves_source_spacing(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    /* The function-like body "#x": the # and the parameter carry
     * their whitespace context; the stored record is the input to
     * the expansion-time spelling (spelled "x" here, argument
     * spelled "N" without an invented leading space). */
    SC_TEST_ASSERT(define_from_text(table, "STR(x) # x") == SC_OK);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void undef_removes(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "GONE 1") == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "GONE", 4u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT(sc_macro_undef(table, id) == SC_OK);
    SC_TEST_ASSERT(sc_macro_lookup(table, id) == NULL);
    SC_TEST_ASSERT(sc_macro_undef(table, id) == SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 0u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void define_hash_constraints(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);

    /* ## at the start of the list: error. */
    errors_before = test_diag_errors;
    SC_TEST_ASSERT(define_from_text(table, "BAD ## x") != SC_OK);
    SC_TEST_ASSERT(test_diag_errors > errors_before);

    /* ## at the end of the list: error. */
    errors_before = test_diag_errors;
    SC_TEST_ASSERT(define_from_text(table, "BAD2 x ##") != SC_OK);
    SC_TEST_ASSERT(test_diag_errors > errors_before);

    /* # in an object like macro: error (C23 UB; diagnosed). */
    errors_before = test_diag_errors;
    SC_TEST_ASSERT(define_from_text(table, "BAD3 # x") != SC_OK);
    SC_TEST_ASSERT(test_diag_errors > errors_before);

    /* # not followed by a parameter: error. */
    errors_before = test_diag_errors;
    SC_TEST_ASSERT(define_from_text(table, "BAD4(x) # y") != SC_OK);
    SC_TEST_ASSERT(test_diag_errors > errors_before);

    /* None of the rejected defines were stored. */
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 0u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- expansion: object like ----------------------------------------------- */

static void expand_object_like(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ANSWER 42") == SC_OK);

    ex = expand_begin("ANSWER", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 2u);

    /* A chain of distinct object macros fully expands. */
    SC_TEST_ASSERT(define_from_text(table, "HALF ANSWER") == SC_OK);
    ex = expand_begin("HALF", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 2u);

    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_indirect_chain(void)
{
    /* a -> b -> c -> 7: distinct macros expand fully (work stack
     * grows; only blue paint is bounded). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "c 7") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "b c") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "a b") == SC_OK);
    ex = expand_begin("a", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 1u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_blue_paint_recursive(void)
{
    /* f(f(1)): C23 6.10.5.1 expands each argument fully BEFORE
     * substitution, and only the OUTER f is blue while the
     * argument is pre expanded, so the inner f(1) IS an
     * invocation: the argument prescan yields 1 and the single
     * output token below is correct. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "f(x) x") == SC_OK);
    ex = expand_begin("f(f(1))", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    /* The argument f(1) is fully macro expanded BEFORE substitution
     * (C23 6.10.5.1); the inner f is NOT blue during the prescan,
     * so f(f(1)) yields exactly 1. */
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 1u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_object_recursive_blue(void)
{
    /* Object like self reference: N expands to N + 1 once, the
     * inner N stays blue (C23 6.10.5.4). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "N N + 1") == SC_OK);
    ex = expand_begin("N", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_str_equal(result.spellings[0],
                                (SC_String){ "N", 1u }));
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_PLUS);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_PP_NUMBER);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_mixed_source_and_macro_tokens(void)
{
    /* Tokens around a macro pass through in order. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ID int") == SC_OK);
    ex = expand_begin("x ID y", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_str_equal(result.spellings[0],
                                (SC_String){ "x", 1u }));
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_KW_INT);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_IDENTIFIER);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_eof_once_then_repeat(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    SC_Token out;
    SC_Status status;
    int i;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    ex = expand_begin("x", table);
    SC_TEST_ASSERT(ex != NULL);
    status = sc_macro_expand_next(ex, &out);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(out.kind, SC_TOKEN_IDENTIFIER);
    status = sc_macro_expand_next(ex, &out);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(out.kind, SC_TOKEN_EOF);
    for (i = 0; i < 3; ++i) {
        status = sc_macro_expand_next(ex, &out);
        SC_TEST_ASSERT(status == SC_OK);
        SC_TEST_ASSERT_EQ_U64(out.kind, SC_TOKEN_EOF);
    }
    sc_macro_expand_destroy(ex);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- expansion: function like --------------------------------------------- */

static void expand_function_like_args(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ADD(x,y) (x + y)") == SC_OK);
    ex = expand_begin("ADD(1, 2)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    /* ( 1 + 2 ) */
    SC_TEST_ASSERT_EQ_U64(count, 5u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_LPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_PLUS);
    SC_TEST_ASSERT_EQ_U64(result.tokens[3].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[4].kind, SC_TOKEN_RPAREN);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_nested_macro_args(void)
{
    /* Arguments are fully expanded BEFORE substitution (C23
     * 6.10.5.1): ADD(DOUBLE(1), 2) sees 2 1 as the first argument.
     */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "DOUBLE(x) (x + x)") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "ADD(x,y) (x + y)") == SC_OK);
    ex = expand_begin("ADD(DOUBLE(1), 2)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    /* ( ( 1 + 1 ) + 2 ) */
    SC_TEST_ASSERT_EQ_U64(count, 9u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_LPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_LPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[3].kind, SC_TOKEN_PLUS);
    SC_TEST_ASSERT_EQ_U64(result.tokens[4].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[5].kind, SC_TOKEN_RPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[6].kind, SC_TOKEN_PLUS);
    SC_TEST_ASSERT_EQ_U64(result.tokens[7].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[8].kind, SC_TOKEN_RPAREN);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_parens_in_args(void)
{
    /* Commas inside nested parens do NOT split arguments. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "FIRST(a,b) a") == SC_OK);
    ex = expand_begin("FIRST((1, 2), 3)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    /* ( 1 , 2 ) : the whole parenthesized comma list is ONE arg. */
    SC_TEST_ASSERT_EQ_U64(count, 5u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_LPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_COMMA);
    SC_TEST_ASSERT_EQ_U64(result.tokens[3].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[4].kind, SC_TOKEN_RPAREN);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_empty_args(void)
{
    /* Empty arguments are legal; an empty substituted parameter
     * contributes nothing. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "WRAP(x) [x]") == SC_OK);
    ex = expand_begin("WRAP()", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_LBRACKET);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_RBRACKET);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_arg_count_mismatch_error(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "PAIR(x,y) x y") == SC_OK);
    errors_before = test_diag_errors;
    ex = expand_begin("PAIR(1)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT(test_diag_errors > errors_before);
    (void)count;
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_unterminated_invocation(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "ONE(x) x") == SC_OK);
    errors_before = test_diag_errors;
    ex = expand_begin("ONE(1", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT(test_diag_errors > errors_before);
    (void)count;
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_macro_not_followed_by_paren(void)
{
    /* A function like macro name NOT followed by '(' is left
     * alone (C23 6.10.5.1). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "CALL(x) x") == SC_OK);
    ex = expand_begin("CALL ; CALL [1]", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    /* CALL ; CALL [ 1 ] : neither occurrence is an invocation. */
    SC_TEST_ASSERT_EQ_U64(count, 6u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_str_equal(result.spellings[0],
                                (SC_String){ "CALL", 4u }));
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_SEMICOLON);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[3].kind, SC_TOKEN_LBRACKET);
    SC_TEST_ASSERT_EQ_U64(result.tokens[4].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[5].kind, SC_TOKEN_RBRACKET);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- stringize and paste --------------------------------------------------- */

static void expand_stringize_basic(void)
{
    /* STR(x) builds "x": kind STRING_CONST, length includes both
     * quotes; the bytes were verified through the paste capture
     * path in expand_stringize_exact_bytes below. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "STR(x) # x") == SC_OK);
    ex = expand_begin("STR(hello)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 7u); /* "hello" */
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_stringize_whitespace_collapse(void)
{
    /* Multiple argument tokens stringize with single spaces
     * between them (C23 6.10.3.2). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "STR(x) # x") == SC_OK);
    ex = expand_begin("STR(a + b)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    /* "a + b" : 3 spellings joined by single spaces = 7 bytes. */
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 7u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_stringize_quote_escape(void)
{
    /* A string literal argument stringizes with its quotes
     * escaped: STR("a") -> "\\"a\\"" (2 quotes + 2 escapes + a +
     * 2 quotes = 8 bytes inside the outer quotes). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "STR(x) # x") == SC_OK);
    ex = expand_begin("STR(\"a\")", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    /* The argument spelling "a" is 3 bytes; both quotes escape to
     * 2 bytes each, plus the 2 enclosing quotes: 1 + 2 + 1 + 2 + 1
     * = 7 bytes. */
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 7u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_stringize_exact_bytes(void)
{
    /* Byte exact stringize verification through the relex capture:
     * PASTE_STR(x) # x ## y relexes the joined spelling, and the
     * capture buffer then contains the stringize bytes followed by
     * 'y'. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "PSTR(x) # x ## y") == SC_OK);
    capture_reset();
    ex = expand_begin("PSTR(ab)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT(capture_valid);
    /* joined spelling: "ab" (4 bytes) + y = 5 bytes */
    SC_TEST_ASSERT_EQ_U64(capture_len, 5u);
    SC_TEST_ASSERT(capture_buf[0] == '"');
    SC_TEST_ASSERT(capture_buf[1] == 'a');
    SC_TEST_ASSERT(capture_buf[2] == 'b');
    SC_TEST_ASSERT(capture_buf[3] == '"');
    SC_TEST_ASSERT(capture_buf[4] == 'y');
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_paste_valid(void)
{
    /* CAT(a,b) a ## b pastes identifiers into one; the relex
     * callback sees the exact joined spelling. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a ## b") == SC_OK);
    capture_reset();
    ex = expand_begin("CAT(xy, z)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(capture_valid);
    SC_TEST_ASSERT_EQ_U64(capture_len, 3u);
    /* The pasted identifier spelling is "xyz". */
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "xyz", 3u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].value, id);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_paste_invalid_error(void)
{
    /* BADPASTE(1, +2): the right argument is two tokens (+ and
     * 2), the paste merges the left pp-number 1 with the FIRST
     * right token +, and the joined spelling "1+" relexes as
     * TWO tokens (1 and +), not one. The engine diagnoses
     * "pasting forms an invalid token" and the remaining right
     * tokens never enter the result. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "BADPASTE(a,b) a ## b") ==
                   SC_OK);
    errors_before = test_diag_errors;
    capture_reset();
    ex = expand_begin("BADPASTE(1, +2)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT(test_diag_errors > errors_before);
    (void)count;
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void expand_paste_placemarker_empty_arg(void)
{
    /* ## with an empty argument: the other operand survives
     * (C23 placemarker semantics). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "GLUE(a,b) a ## b") == SC_OK);
    capture_reset();
    ex = expand_begin("GLUE(x, )", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "x", 1u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].value, id);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- paste operand shapes and engine contract edges ---------------------- */

static void paste_empty_left_operand(void)
{
    /* CAT(,): BOTH ## operands are empty arguments, so the two
     * placemarkers merge into one placemarker that the emit path
     * strips: zero output tokens, no diagnostic, and no crash
     * (the placemarker path once read past the result buffer).
     * Verified against the current engine. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a##b") == SC_OK);
    errors_before = test_diag_errors;
    ex = expand_begin("CAT(,)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 0u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, errors_before);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void paste_empty_left_with_right(void)
{
    /* CAT(,y): an empty left argument contributes a placemarker
     * and placemarker ## x yields x unchanged, so the output is
     * exactly one token with the right argument's spelling. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a##b") == SC_OK);
    ex = expand_begin("CAT(,y)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "y", 1u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].value, id);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void paste_multi_token_right_uses_first(void)
{
    /* G(x, y z): the merge consumes the LAST token of the left
     * series and the FIRST token of the right argument, and the
     * remaining right tokens follow the merged token (C23
     * 6.10.5.3), so the output is the identifier xy followed by
     * z. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "G(a,b) a##b") == SC_OK);
    capture_reset();
    ex = expand_begin("G(x, y z)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "xy", 2u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].value, id);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "z", 1u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].value, id);
    /* The joined spelling handed to the relex callback was xy. */
    SC_TEST_ASSERT(capture_valid);
    SC_TEST_ASSERT_EQ_U64(capture_len, 2u);
    SC_TEST_ASSERT(capture_buf[0] == 'x');
    SC_TEST_ASSERT(capture_buf[1] == 'y');
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void paste_multi_token_left(void)
{
    /* G2(x y, z): the LEFT series has two tokens; the merge
     * consumes its LAST token (y) with the FIRST token of the
     * right series (z), and the remaining left token PRECEDES the
     * merged token, so the output is x then yz (C23 6.10.5.3). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "G2(a,b) a##b") == SC_OK);
    capture_reset();
    ex = expand_begin("G2(x y, z)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 2u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "x", 1u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].value, id);
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){ "yz", 2u },
                                      &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].value, id);
    /* The joined spelling handed to the relex callback was yz. */
    SC_TEST_ASSERT(capture_valid);
    SC_TEST_ASSERT_EQ_U64(capture_len, 2u);
    SC_TEST_ASSERT(capture_buf[0] == 'y');
    SC_TEST_ASSERT(capture_buf[1] == 'z');
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void paste_valid_punctuator(void)
{
    /* P2(+,+): the joined spelling ++ relexes as exactly one
     * SC_TOKEN_PLUSPLUS token. The output token is macro owned
     * and its bytes resolve through the table view, so the
     * assertion covers both the kind and the stored spelling. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_String view;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "P2(a,b) a##b") == SC_OK);
    capture_reset();
    ex = expand_begin("P2(+,+)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PLUSPLUS);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 2u);
    /* The joined spelling handed to the relex callback was ++. */
    SC_TEST_ASSERT(capture_valid);
    SC_TEST_ASSERT_EQ_U64(capture_len, 2u);
    SC_TEST_ASSERT(capture_buf[0] == '+');
    SC_TEST_ASSERT(capture_buf[1] == '+');
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){ "++", 2u }));
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void stringize_macro_argument_operand(void)
{
    /* S(V) with V defined as 42. C23 6.10.5.2: the # operand is
     * the parameter's argument WITHOUT macro expansion, so the
     * string literal is "V" (raw argument spelling; the fixed
     * engine stringizes inv->raw, matching gcc). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_String view;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "V 42") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "S(x) # x") == SC_OK);
    ex = expand_begin("S(V)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 3u);
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){ "\"V\"", 3u }));
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void paste_macro_argument_operands(void)
{
    /* CAT(A,B) with A defined as 1 and B as 2. C23 6.10.5.3: the
     * ## operands are the arguments WITHOUT macro expansion, so
     * the paste forms the identifier AB (raw argument spellings;
     * the fixed engine uses inv->raw, matching gcc). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_String view;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "A 1") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "B 2") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a##b") == SC_OK);
    ex = expand_begin("CAT(A,B)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, 2u);
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){ "AB", 2u }));
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void table_view_unit(void)
{
    /* sc_macro_table_view resolves the bytes of a macro owned
     * output token: NUM 425 emits a token with the macro file id
     * whose (offset, length) slice the exact body spelling, and
     * offset 0 is the anchor byte of the spelling stream, which
     * is rejected as an empty view. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    SC_String view;
    SC_String anchor;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "NUM 425") == SC_OK);
    ex = expand_begin("NUM", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){ "425", 3u }));
    /* Offset 0 is the anchor byte and yields an EMPTY view. */
    anchor = sc_macro_table_view(table, 0u, 0u);
    SC_TEST_ASSERT(anchor.data == NULL);
    SC_TEST_ASSERT_EQ_U64(anchor.length, 0u);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void relex_null_pastes_diagnosed(void)
{
    /* Without a relex callback, a paste that needs one is
     * diagnosed as an invalid paste and the engine resynchronizes
     * (the documented relex == NULL contract of macro.h). */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a##b") == SC_OK);
    errors_before = test_diag_errors;
    mem_text(&driver_mem, "CAT(x,y)");
    ex = sc_macro_expand_create(table, mem_source_pull, &driver_mem,
                                mem_spell, &driver_mem, NULL, NULL);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT(test_diag_errors > errors_before);
    SC_TEST_ASSERT(test_last_message_contains("pasting forms an invalid"
                                              " token"));
    /* The drain records the error token and stops. */
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_ERROR);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

static void boundary_invocation_diagnosed(void)
{
    /* ALIAS F followed by (1): the function like name F ends the
     * ALIAS replacement list and the '(' would arrive from the
     * source stream. The wave 2 restriction (macro.h KNOWN WAVE 2
     * RESTRICTIONS) diagnoses this exactly ONCE and delivers F
     * unexpanded, so the output passes F ( 1 ) through. gcc
     * expands across the boundary; the documented restriction is
     * pinned here instead. */
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    uint32_t errors_before;
    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "F(x) [x]") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "ALIAS F") == SC_OK);
    errors_before = test_diag_errors;
    ex = expand_begin("ALIAS(1)", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);
    SC_TEST_ASSERT_EQ_U64(count, 4u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[1].kind, SC_TOKEN_LPAREN);
    SC_TEST_ASSERT_EQ_U64(result.tokens[2].kind, SC_TOKEN_PP_NUMBER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[3].kind, SC_TOKEN_RPAREN);
    SC_TEST_ASSERT(sc_str_equal(result.spellings[0],
                                (SC_String){ "F", 1u }));
    SC_TEST_ASSERT_EQ_U64(test_diag_errors - errors_before, 1u);
    SC_TEST_ASSERT(test_last_message_contains(
        "function-like macro invocation across a replacement"
        " boundary"));
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- spellings beyond the removed 4096 byte window (wave 3) ------------- */

/*
 * The wave 3 macro contract removes the 4096 byte spelling bound
 * (macro.c is bounded only by uint32 offsets and arena failure),
 * so the paste relex path must accept joined spellings of any
 * size: this callback lexes the joined slice IN PLACE (the
 * SC_RelexFn contract keeps the bytes alive for the duration of
 * the call) and records them in a larger capture buffer for the
 * exact byte assertions below. MEM_BIG_SPELL_MAX bounds only the
 * TEST capture, not the engine; a longer spelling sets
 * capture_big_truncated so a test can never mistake a captured
 * prefix for the full joined bytes.
 */
#define MEM_BIG_SPELL_MAX 8192u

static char capture_big_buf[MEM_BIG_SPELL_MAX];
static size_t capture_big_len;
static bool capture_big_valid;
static bool capture_big_truncated;

static void capture_big_reset(void)
{
    capture_big_valid = false;
    capture_big_truncated = false;
    capture_big_len = 0u;
}

static SC_Status mem_relex_big(void *user, SC_String spelling,
                               SC_Token *out)
{
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Token first;
    SC_Token second;
    size_t i;

    (void)user;
    out->kind = SC_TOKEN_ERROR;
    out->flags = SC_TOKEN_FLAG_NONE;

    capture_big_len = spelling.length;
    capture_big_truncated = spelling.length > sizeof(capture_big_buf);
    for (i = 0u; i < spelling.length && i < sizeof(capture_big_buf); ++i) {
        capture_big_buf[i] = spelling.data[i];
    }
    capture_big_valid = true;

    /* No length rejection and no copy: the contract guarantees the
     * join bytes for the duration of the call. */
    input.data = spelling.data;
    input.length = spelling.length;
    lexer_input.file_id = 1u;
    lexer_input.input = &input;
    lexer = sc_lexer_create(&lexer_input);
    if (lexer == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (sc_lexer_next(lexer, &first) != SC_OK) {
        sc_lexer_destroy(lexer);
        return SC_OK; /* invalid paste signal per the contract */
    }
    if (first.kind == SC_TOKEN_EOF) {
        *out = first;
        sc_lexer_destroy(lexer);
        return SC_OK;
    }
    if (sc_lexer_next(lexer, &second) != SC_OK) {
        sc_lexer_destroy(lexer);
        return SC_OK;
    }
    sc_lexer_destroy(lexer);
    if (second.kind != SC_TOKEN_EOF) {
        return SC_OK; /* multiple tokens: an invalid paste per C23 */
    }
    if (first.kind == SC_TOKEN_IDENTIFIER) {
        SC_String view;
        uint32_t id = 0u;

        view.data = spelling.data + first.offset;
        view.length = first.length;
        if (sc_interner_intern(test_interner, view, &id) != SC_OK) {
            return SC_OUT_OF_MEMORY;
        }
        first.value = id;
    }
    *out = first;
    return SC_OK;
}

/* Like expand_begin, but bound to the length unbounded relex
 * callback for the beyond 4096 paste tests. */
static SC_MacroExpander *expand_begin_big(const char *text,
                                          SC_MacroTable *table)
{
    mem_text(&driver_mem, text);
    return sc_macro_expand_create(table, mem_source_pull, &driver_mem,
                                  mem_spell, &driver_mem, mem_relex_big,
                                  NULL);
}

/* Writes count copies of ch at dst+used; returns the new used
 * length. Every caller sizes its own buffer for the request. */
static size_t macro_fill(char *dst, size_t used, char ch, size_t count)
{
    size_t i;

    for (i = 0u; i < count; ++i) {
        dst[used + i] = ch;
    }
    return used + count;
}

/* Two 2050 byte identifier arguments paste to one 4100 byte
 * identifier: the wave 2 engine rejected joins at its 4096 byte
 * spelling window; wave 3 bounds them only by uint32 offsets and
 * arena failure (macro.c contract). The relex callback must see
 * the exact joined bytes and the emitted identifier must carry
 * the full spelling. */
#define PASTE_HALF 2050u
#define PASTE_JOIN (2u * PASTE_HALF) /* 4100 > 4096 */

static void paste_join_beyond_4096(void)
{
    static char invocation[4u + PASTE_JOIN + 3u];
    static char expected[PASTE_JOIN];
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    size_t used = 0u;
    uint32_t errors_before;
    SC_String joined;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);

    invocation[used++] = 'C';
    invocation[used++] = 'A';
    invocation[used++] = 'T';
    invocation[used++] = '(';
    used = macro_fill(invocation, used, 'a', PASTE_HALF);
    invocation[used++] = ',';
    used = macro_fill(invocation, used, 'b', PASTE_HALF);
    invocation[used++] = ')';
    invocation[used] = '\0';
    (void)macro_fill(expected, 0u, 'a', PASTE_HALF);
    (void)macro_fill(expected, PASTE_HALF, 'b', PASTE_HALF);

    SC_TEST_ASSERT(define_from_text(table, "CAT(a,b) a##b") == SC_OK);
    errors_before = test_diag_errors;
    capture_big_reset();
    ex = expand_begin_big(invocation, table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);

    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(test_diag_errors, errors_before);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    /* The relex callback saw the exact 4100 joined bytes. */
    SC_TEST_ASSERT(capture_big_valid);
    SC_TEST_ASSERT(!capture_big_truncated);
    SC_TEST_ASSERT_EQ_U64(capture_big_len, PASTE_JOIN);
    SC_TEST_ASSERT(sc_str_equal((SC_String){capture_big_buf,
                                            capture_big_len},
                                (SC_String){expected, PASTE_JOIN}));
    /* The emitted identifier resolves to the same full spelling
     * through the interner. */
    SC_TEST_ASSERT(result.tokens[0].value != 0u);
    joined = sc_interner_spelling(in, (uint32_t)result.tokens[0].value);
    SC_TEST_ASSERT_EQ_U64(joined.length, PASTE_JOIN);
    SC_TEST_ASSERT(sc_str_equal(joined, (SC_String){expected,
                                                    PASTE_JOIN}));

    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* STR(<4200 a's>) must produce one 4202 byte string literal: the
 * wave 2 engine dropped stringize results at its 4096 byte
 * window; wave 3 stores them in the macro spelling arena with no
 * byte ceiling. Identifier bytes need no escaping, so the
 * expected literal is the argument spelling between the two
 * enclosing quotes. */
#define STRINGIZE_ARG 4200u
#define STRINGIZE_RESULT (STRINGIZE_ARG + 2u) /* 4202 > 4096 */

static void stringize_beyond_4096(void)
{
    static char invocation[4u + STRINGIZE_ARG + 2u];
    static char expected[STRINGIZE_RESULT];
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    size_t used = 0u;
    SC_String view;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);

    invocation[used++] = 'S';
    invocation[used++] = 'T';
    invocation[used++] = 'R';
    invocation[used++] = '(';
    used = macro_fill(invocation, used, 'a', STRINGIZE_ARG);
    invocation[used++] = ')';
    invocation[used] = '\0';
    expected[0] = '"';
    (void)macro_fill(expected, 1u, 'a', STRINGIZE_ARG);
    expected[STRINGIZE_RESULT - 1u] = '"';

    SC_TEST_ASSERT(define_from_text(table, "STR(x) #x") == SC_OK);
    ex = expand_begin(invocation, table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);

    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, STRINGIZE_RESULT);
    /* The full literal bytes resolve through the macro spelling
     * arena (the output token is macro owned). */
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){expected,
                                                  STRINGIZE_RESULT}));

    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* A #define body that IS one string literal longer than 4096
 * bytes: the definition stores the body spelling in the macro
 * spelling arena (wave 3 removed the byte ceiling; wave 2 failed
 * the define), and one expansion emits the full literal. */
#define BODY_LITERAL 4100u
#define BODY_TOTAL (BODY_LITERAL + 2u) /* 4102 > 4096 */

static void define_body_long_string_literal(void)
{
    static char text[8u + BODY_TOTAL + 1u]; /* "LONGSTR " + literal */
    static char expected[BODY_TOTAL];
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;
    SC_MacroExpander *ex;
    ExpansionResult result;
    size_t count;
    size_t used = 0u;
    uint32_t id = 0u;
    const SC_MacroRecord *record;
    SC_String view;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);

    used = macro_fill(text, used, 'L', 1u);
    used = macro_fill(text, used, 'O', 1u);
    used = macro_fill(text, used, 'N', 1u);
    used = macro_fill(text, used, 'G', 1u);
    used = macro_fill(text, used, 'S', 1u);
    used = macro_fill(text, used, 'T', 1u);
    used = macro_fill(text, used, 'R', 1u);
    used = macro_fill(text, used, ' ', 1u);
    text[used++] = '"';
    used = macro_fill(text, used, 'x', BODY_LITERAL);
    text[used++] = '"';
    text[used] = '\0';
    expected[0] = '"';
    (void)macro_fill(expected, 1u, 'x', BODY_LITERAL);
    expected[BODY_TOTAL - 1u] = '"';

    SC_TEST_ASSERT(define_from_text(table, text) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_macro_count(table), 1u);
    /* The stored body is one string literal token with the full
     * spelling length. */
    SC_TEST_ASSERT(sc_interner_intern(in, (SC_String){"LONGSTR", 7u},
                                      &id) == SC_OK);
    record = sc_macro_lookup(table, id);
    SC_TEST_ASSERT(record != NULL);
    SC_TEST_ASSERT_EQ_U64(record->body_count, 1u);
    SC_TEST_ASSERT_EQ_U64(record->body[0].kind, SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(record->body[0].length, BODY_TOTAL);

    ex = expand_begin("LONGSTR", table);
    SC_TEST_ASSERT(ex != NULL);
    count = expand_drain(ex, &result);
    sc_macro_expand_destroy(ex);

    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].kind, SC_TOKEN_STRING_CONST);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].file_id, SC_MACRO_FILE_ID);
    SC_TEST_ASSERT_EQ_U64(result.tokens[0].length, BODY_TOTAL);
    view = sc_macro_table_view(table,
                               (uint32_t)result.tokens[0].offset,
                               result.tokens[0].length);
    SC_TEST_ASSERT(view.data != NULL);
    SC_TEST_ASSERT(sc_str_equal(view, (SC_String){expected,
                                                  BODY_TOTAL}));

    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}

/* ---- suite ----------------------------------------------------------------- */
/*
 * Review board W4-R1 F3: redefinition comparison is whitespace
 * transparent (C23 6.10.5p2). `#define M 1+2` followed by
 * `#define M 1 + 2` is the SAME definition (token sequences equal;
 * the HAD_WS spelling metadata must not participate). The pre-fix
 * comparator rejected it.
 */
static void redefine_whitespace_transparent(void)
{
    SC_Interner *in = sc_interner_create();
    SC_MacroTable *table;

    SC_TEST_ASSERT(in != NULL);
    test_interner = in;
    table = sc_macro_table_create(in);
    SC_TEST_ASSERT(table != NULL);
    SC_TEST_ASSERT(define_from_text(table, "M 1+2") == SC_OK);
    SC_TEST_ASSERT(define_from_text(table, "M 1 + 2") == SC_OK);
    sc_macro_table_destroy(table);
    sc_interner_destroy(in);
    test_interner = NULL;
}



const SC_Test sc_macro_test_table[] = {
    {"macro/redefine_whitespace_transparent",
      redefine_whitespace_transparent},
    { "macro/suite_setup", macro_suite_setup },
    { "macro/table_create_and_counts", table_create_and_counts },
    { "macro/define_object_like_lookup", define_object_like_lookup },
    { "macro/define_function_like_params", define_function_like_params },
    { "macro/redefine_identical_ok", redefine_identical_ok },
    { "macro/redefine_different_error", redefine_different_error },
    { "macro/undef_removes", undef_removes },
    { "macro/define_hash_constraints", define_hash_constraints },
    { "macro/expand_object_like", expand_object_like },
    { "macro/expand_indirect_chain", expand_indirect_chain },
    { "macro/expand_blue_paint_recursive", expand_blue_paint_recursive },
    { "macro/expand_object_recursive_blue", expand_object_recursive_blue },
    { "macro/expand_mixed_source_and_macro_tokens",
      expand_mixed_source_and_macro_tokens },
    { "macro/expand_eof_once_then_repeat", expand_eof_once_then_repeat },
    { "macro/expand_function_like_args", expand_function_like_args },
    { "macro/expand_nested_macro_args", expand_nested_macro_args },
    { "macro/expand_parens_in_args", expand_parens_in_args },
    { "macro/expand_empty_args", expand_empty_args },
    { "macro/expand_arg_count_mismatch_error",
      expand_arg_count_mismatch_error },
    { "macro/expand_unterminated_invocation",
      expand_unterminated_invocation },
    { "macro/expand_macro_not_followed_by_paren",
      expand_macro_not_followed_by_paren },
    { "macro/expand_stringize_basic", expand_stringize_basic },
    { "macro/expand_stringize_whitespace_collapse",
      expand_stringize_whitespace_collapse },
    { "macro/expand_stringize_quote_escape",
      expand_stringize_quote_escape },
    { "macro/expand_stringize_exact_bytes", expand_stringize_exact_bytes },
    { "macro/expand_paste_valid", expand_paste_valid },
    { "macro/expand_paste_invalid_error", expand_paste_invalid_error },
    { "macro/expand_paste_placemarker_empty_arg",
      expand_paste_placemarker_empty_arg },
    { "macro/paste_empty_left_operand", paste_empty_left_operand },
    { "macro/paste_empty_left_with_right", paste_empty_left_with_right },
    { "macro/paste_multi_token_right_uses_first",
      paste_multi_token_right_uses_first },
    { "macro/paste_multi_token_left", paste_multi_token_left },
    { "macro/paste_valid_punctuator", paste_valid_punctuator },
    { "macro/stringize_macro_argument_operand",
      stringize_macro_argument_operand },
    { "macro/paste_macro_argument_operands",
      paste_macro_argument_operands },
    { "macro/table_view_unit", table_view_unit },
    { "macro/relex_null_pastes_diagnosed", relex_null_pastes_diagnosed },
    { "macro/boundary_invocation_diagnosed", boundary_invocation_diagnosed },
    { "macro/undef_then_redefine_serves_new_body",
      undef_then_redefine_serves_new_body },
    { "macro/object_like_body_pastes", object_like_body_pastes },
    { "macro/stringize_spelling_preserves_source_spacing",
      stringize_spelling_preserves_source_spacing },
    { "macro/paste_join_beyond_4096", paste_join_beyond_4096 },
    { "macro/stringize_beyond_4096", stringize_beyond_4096 },
    { "macro/define_body_long_string_literal",
      define_body_long_string_literal },
};

const size_t sc_macro_test_table_count =
    sizeof(sc_macro_test_table) / sizeof(sc_macro_test_table[0]);
