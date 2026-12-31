#ifndef SPACEYC_PARSER_H
#define SPACEYC_PARSER_H

#include "scstd/base.h"
#include "preprocessor.h"
#include "type.h"
#include "symbol.h"

/*
 * Translation unit declaration parser (design sections 2.3, 3.6;
 * plan.md M4).
 *
 * Parses external declarations from the fully preprocessed token
 * stream: declaration specifiers, init declarator lists, declarators
 * through src/declarator.h, static_assert declarations, and symbol
 * binding through the M3 symbol table. There is no AST; each
 * completed declaration is reduced to a symbol binding and the
 * scratch state is rewound (design section 3.1).
 *
 * Milestone scope (plan.md M4, design 1.4 profile): pointer, array,
 * and function declarators; typedef, extern, static, register, and
 * auto storage classes in their C23 valid forms; const, volatile,
 * and restrict qualifiers; prototype declarations including unnamed
 * parameters; tentative definitions; struct, union, and enum tag
 * declarations without member lists; static_assert in its basic
 * literal form under both spellings. Every other construct is
 * recognized and diagnosed as unsupported, never silently accepted
 * or approximated: function definitions (compound statements arrive
 * with M6), initializers and non literal constant expressions (M5),
 * variadic prototypes, variably modified arrays, constexpr, thread
 * local, typeof, alignas, _BitInt, decimal floating, _Atomic,
 * _Complex, nullptr, and attribute specifiers.
 *
 * Nesting discipline (design 3.6): parameter declarators nest inside
 * parameter lists. The parser keeps its scan state in explicit
 * growable stacks (parser scratch arena) and the declarator op stack
 * watermark protocol from src/declarator.h; no input controlled
 * nesting uses host language recursion.
 *
 * Module boundary (design 3.2): the parser owns grammar sequencing,
 * the C23 specifier combination rules, and diagnostics. It borrows
 * the preprocessor (token stream, spellings, locations), the
 * interner (identifier ids), the M3 type table, and the M3 symbol
 * table; it creates none of them. The declarator op stack is the one
 * exception: sc_parser_create borrows the live singleton when one
 * exists and creates (and then owns, releasing it at destroy) when
 * none does (src/declarator.h records the accessor). All three
 * singletons plus a live preprocessor must exist when
 * sc_parser_run is called.
 *
 * Diagnostics: emitted through sc_diag_emit with locations resolved
 * through sc_pp_locate. Error recovery skips to the next semicolon
 * (or end of file) and continues, so one translation unit reports
 * more than one error; recovery is bounded and always makes
 * progress.
 */

typedef struct SC_Parser SC_Parser;

/*
 * Creates the parser. pp must be a live preprocessor whose next
 * token is the first token of the translation unit; types and
 * symbols must be live singleton tables. All are borrowed, not
 * owned: the caller destroys them after the parser. NULL pp, types,
 * or symbols is rejected with NULL (caller error, tested). Returns
 * NULL only when the parser scratch arena cannot be initialized.
 */
SC_Parser *sc_parser_create(SC_Preprocessor *pp, SC_TypeTable *types,
                            SC_SymbolTable *symbols);

/*
 * Releases the live parser and its scratch arena; borrowed singletons
 * are untouched. The handle follows the codebase singleton pattern:
 * one parser may be live at a time, so the call releases the live
 * parser.
 */
void sc_parser_destroy(SC_Parser *parser);

/*
 * Parses external declarations until the preprocessor reports end of
 * input. Returns SC_OK when the translation unit parsed without an
 * error level diagnostic, SC_ERROR when at least one error was
 * emitted (the error count is available through
 * sc_parser_error_count), and SC_OUT_OF_MEMORY when a resource
 * failure stopped the parse. Every token is consumed exactly once
 * and the preprocessor is left at end of input on return.
 */
SC_Status sc_parser_run(SC_Parser *parser);

/* Error level diagnostics emitted by this parser instance. */
uint32_t sc_parser_error_count(const SC_Parser *parser);

/*
 * Counters for --stats and tests. completed counts every external
 * declaration that bound symbols or was a well formed static_assert;
 * rejected counts declarations diagnosed as unsupported (they still
 * complete; a rejected declaration is not an error).
 */
uint32_t sc_parser_decl_count(const SC_Parser *parser);
uint32_t sc_parser_rejected_count(const SC_Parser *parser);

#endif
