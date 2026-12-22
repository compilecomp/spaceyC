#ifndef SPACEYC_PREPROCESSOR_H
#define SPACEYC_PREPROCESSOR_H

#include "scstd/base.h"
#include "token.h"

/*
 * Streaming preprocessor (design sections 2.2, 3.2; milestone M2).
 *
 * The preprocessor is a preprocessing-token transformer. It MUST
 * NOT construct a complete expanded translation unit in memory:
 * expanded tokens are produced one at a time on demand into a
 * caller-provided SC_Token (design section 2.2). The expansion
 * stack is arena-backed and iterative; host recursion proportional
 * to macro nesting is forbidden (design section 2.2, macro and
 * source ownership).
 *
 * Macro replacement lists own their spelling data: identifier
 * spellings are interned (interner.h) and literal spellings are
 * copied once into the macro arena. No token produced by expansion
 * retains a pointer into a source mapping that may be unmapped
 * (design section 0.3 rule 4). Tokens coming straight from a live
 * source mapping keep its (file_id, offset, length) reference.
 *
 * Supported directives (design section 2.2): #include, #define,
 * #undef, #if, #ifdef, #ifndef, #elif, #else, #endif, #error,
 * #line. #pragma once is a documented implementation extension.
 * Recognized but unsupported: #elifdef, #elifndef, #warning,
 * #embed, #include_next, __has_include, __has_embed, #pragma
 * (other than once). Unsupported forms produce an explicit
 * diagnostic and never leak unexpanded directive text to the
 * parser (design section 2.2).
 *
 * Variadic macros, __VA_OPT__, and #embed are staged later and
 * MUST be diagnosed as unsupported, never silently accepted.
 */

typedef struct SC_Preprocessor SC_Preprocessor;

typedef struct {
    uint32_t file_id;       /* main translation-unit file */
    const SC_Bytes *input;  /* main file mapping, owned by caller */
} SC_PreprocessorInput;

SC_Preprocessor *sc_pp_create(const SC_PreprocessorInput *input);
void sc_pp_destroy(SC_Preprocessor *pp);

/*
 * Produces the next fully preprocessed token (the token stream a
 * parser would consume). EOF is produced exactly once, then
 * repeated. Returns SC_OK for every token including diagnostic
 * errors already emitted through sc_diag_emit.
 */
SC_Status sc_pp_next(SC_Preprocessor *pp, SC_Token *out);

uint32_t sc_pp_error_count(const SC_Preprocessor *pp);
uint32_t sc_pp_token_count(const SC_Preprocessor *pp);

/*
 * Include search paths. Applied in order: -I paths in command-line
 * order, then the directory of the including file (quoted form).
 * Angle-bracket includes search only -I paths. Must be configured
 * before the first sc_pp_next call.
 */
SC_Status sc_pp_add_include_path(SC_Preprocessor *pp, SC_String path);

/*
 * Command-line macro definitions: -D NAME and -D NAME=VALUE.
 * VALUE may be empty (NAME= defines to 1 when no '=' is present).
 * Applied in command-line order before preprocessing starts.
 */
SC_Status sc_pp_define_cli(SC_Preprocessor *pp, SC_String name, SC_String replacement);

/*
 * -U NAME: undefines after CLI defines (and predefined macros).
 */
SC_Status sc_pp_undef_cli(SC_Preprocessor *pp, SC_String name);

/* Diagnostics helpers shared with compiler.c (source location). */
SC_Status sc_pp_locate(const SC_Preprocessor *pp, uint32_t file_id,
                       uint64_t offset, uint32_t *line, uint32_t *column);

/*
 * True when the preprocessor is inside a skipped conditional group
 * (for #error-suppression testing). Exposed for tests only.
 */
bool sc_pp_in_skipped_group(const SC_Preprocessor *pp);

#endif
