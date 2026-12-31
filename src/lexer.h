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
 * Suspended lexer state. The lexer is a single active instance (one
 * file is lexed at a time). sc_lexer_snapshot captures the active
 * state so a caller driving nested input files (preprocessor
 * includes) can suspend the current file, lex another, and resume.
 * `data` points at the caller-owned mapping; the mapping must stay
 * mapped while the snapshot is used. Snapshots are plain values:
 * copying one does not create a second active lexer.
 */
typedef struct {
    uint32_t file_id;
    const unsigned char *data;
    size_t length;
    size_t position;    /* next byte to examine, original-buffer offset */
    uint32_t token_count;
    uint32_t error_count;
    bool eof_emitted;
    bool ws_pending;     /* whitespace or a comment was consumed
                            before the next token (stringize spacing,
                            C23 6.10.5.1p4; SC_TOKEN_FLAG_HAD_WS) */
    bool line_pending;   /* a newline was crossed before the current
                           token: becomes SC_TOKEN_FLAG_BOL on the
                           next token */
} SC_LexerSnapshot;

/* Copies the active lexer state; SC_INVALID_ARGUMENT when none. */
SC_Status sc_lexer_snapshot(const SC_Lexer *lexer, SC_LexerSnapshot *out);

/*
 * Makes a suspended state the active lexer again. The handle is
 * ignored (single instance); the snapshot must have come from
 * sc_lexer_snapshot and its mapping must still be live. The
 * restored lexer continues with its exact token and error counts;
 * resume also re-activates the instance after sc_lexer_destroy.
 * Suspension discipline: at most one suspension may be active per
 * active lexer, and snapshots must be applied in reverse capture
 * order (last captured, first resumed).
 */
SC_Status sc_lexer_resume(SC_Lexer *lexer, const SC_LexerSnapshot *snapshot);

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
