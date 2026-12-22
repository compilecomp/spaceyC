#ifndef SPACEYC_LEXER_H
#define SPACEYC_LEXER_H

#include "scstd/base.h"
#include "token.h"

/*
 * Lexer: turns the mapped source into tokens, one at a time, into
 * a fixed lookahead ring (design sections 2.1 and 3.3). No
 * whole-file token array is built.
 *
 * The lexer implements the observable phase-1..3 order (design
 * section 2.1): newline normalization, backslash-newline splicing
 * before comment recognition, and comment replacement with one
 * whitespace character.
 */
typedef struct SC_Lexer SC_Lexer;

typedef struct {
    uint32_t file_id;
    const SC_Bytes *input; /* owned by the source manager mapping */
} SC_LexerInput;

SC_Lexer *sc_lexer_create(const SC_LexerInput *input);
void sc_lexer_destroy(SC_Lexer *lexer);

/*
 * Produces the next token. Returns SC_OK on any token including
 * SC_TOKEN_ERROR (which carries a diagnostic already emitted).
 * SC_TOKEN_EOF is produced exactly once and then repeated.
 */
SC_Status sc_lexer_next(SC_Lexer *lexer, SC_Token *out);

/* Diagnostics emitted for lexical errors (already streamed). */
uint32_t sc_lexer_error_count(const SC_Lexer *lexer);
uint32_t sc_lexer_token_count(const SC_Lexer *lexer);

#endif
