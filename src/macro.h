#ifndef SPACEYC_MACRO_H
#define SPACEYC_MACRO_H

#include "interner.h"
#include "scstd/base.h"
#include "token.h"

/*
 * Macro table and expansion engine (design sections 2.2 macro
 * ownership, 3.6; C23 6.10). C23 section numbers below cite
 * ISO/IEC 9899:2024.
 *
 * Two roles live in this module:
 *
 *   1. SC_MacroTable: name to macro map over the identifier interner
 *      (src/interner.h). Keys are uint32_t interner IDs; values are
 *      indexes into the table's append only macro record array. The
 *      scstd map (scstd/hash.h) serves this directly because both
 *      key and value are uint32_t.
 *
 *   2. SC_MacroExpander: the iterative expansion engine. It pulls
 *      lexed tokens one at a time through a callback and delivers
 *      expanded tokens one at a time through sc_macro_expand_next.
 *      All per expansion storage is arena backed and rewound when
 *      the expansion's work stack frames drain; the arena lifetime
 *      discipline is documented in macro.c.
 *
 * Macro records own their replacement lists (design section 2.2
 * macro ownership): identifier spellings reference the interner,
 * every other spelling is copied once into the macro spelling arena.
 * No record retains a pointer into a source mapping.
 *
 * Variadic macros, __VA_OPT__, and #embed are out of scope for wave
 * 2 and MUST be diagnosed as unsupported by the directive layer.
 */

/*
 * File id sentinel for macro owned spellings on output tokens: the
 * preprocessor core resolves (offset, length) against the macro
 * spelling arena of the table that produced the token, exactly like
 * a live source mapping. Real file ids are small; this value cannot
 * collide with them.
 */
#define SC_MACRO_FILE_ID ((uint32_t)0xffffffffu)

/* ---- owned replacement token ---------------------------------------- */

/*
 * One owned preprocessing token of a replacement list (design
 * section 2.2). Members are ordered largest alignment first
 * (ACS 18.2); the record is 24 bytes on LP64.
 *
 * spelling_off/length locate the token's bytes:
 *   - identifiers: value carries the interner ID (nonzero) and the
 *     bytes live in the INTERNER (spelling_off is 0, length caches
 *     the interner spelling length so stringize and paste need no
 *     lookup);
 *   - every other kind: the bytes live in the macro spelling arena
 *     at [spelling_off, spelling_off + length).
 *
 * param_index selects the substitution channel (C23 6.10.5.3): a
 * nonnegative value marks an occurrence of that parameter in the
 * replacement list; the expander substitutes the argument tokens
 * for it (or their spellings for # and ##). SC_MACRO_NO_PARAM marks
 * every other token.
 */
typedef struct {
    uint64_t value;        /* interner ID for identifiers; else 0 */
    uint32_t spelling_off; /* macro arena offset; 0 for identifiers */
    uint32_t length;       /* spelling byte length */
    int32_t param_index;   /* parameter slot, or SC_MACRO_NO_PARAM */
    uint16_t kind;         /* SC_TokenKind */
    uint16_t flags;        /* SC_TOKEN_FLAG_* (PREFIXED, DIGRAPH) */
} SC_MacroToken;

#define SC_MACRO_NO_PARAM ((int32_t)-1)

/*
 * Internal marker flag (high bit, no overlap with SC_TOKEN_FLAG_*):
 * a placemarker token stands for an empty ## operand (C23 6.10.5.3)
 * inside the substitution buffer only. Placemarkers are stripped
 * before the result frame is pushed and never reach the output.
 */
#define SC_MACRO_FLAG_PLACEMARKER ((uint16_t)1u << 15)

/* ---- macro record ----------------------------------------------------- */

/*
 * Definition record stored in the table arena. Member order follows
 * largest alignment first (ACS 18.2).
 */
typedef struct {
    SC_MacroToken *body;  /* replacement list, arena array */
    uint32_t *params;     /* parameter interner IDs, arena array */
    size_t body_count;    /* tokens in body */
    uint32_t name_id;     /* interner ID of the macro name */
    uint32_t param_count; /* 0 for object like macros */
    bool function_like;   /* true when defined with '(' */
    bool variadic;        /* always false in wave 2 */
} SC_MacroRecord;

/* ---- core provided callbacks ------------------------------------------ */

/*
 * Pulls the next token of a directive body or of the source stream.
 * The callback MUST deliver exactly one token per call, MUST repeat
 * SC_TOKEN_EOF forever after the stream end, and MUST set
 * SC_TOKEN_FLAG_BOL on the first token of each logical line. The
 * engine treats BOL like any other flag: it never interprets it and
 * never emits a directive introducer itself (the macro.h PUSH/PULL
 * PROTOCOL section below).
 */
typedef SC_Status (*SC_MacroTokenSource)(void *user, SC_Token *out);

/*
 * Resolves the spelling bytes of one token delivered by the token
 * source. The core implements this over its live source mapping
 * (token file_id, offset, length). The returned view is borrowed:
 * the engine copies the bytes it must keep (into the interner or
 * the macro spelling arena) before the next pull. The mapping MUST
 * stay live until the engine stops pulling tokens.
 */
typedef SC_String (*SC_SpellingFn)(void *user, const SC_Token *token);

/*
 * Relexes one joined spelling for ## pasting (C23 6.10.5.3). On
 * success *out holds the single relexed token. The spelling view and
 * its backing bytes remain valid for the DURATION of the call (the
 * engine's join buffer outlives the callback), so the callback may
 * lex the slice directly without copying. A spelling that does not
 * form exactly one valid preprocessing token MUST be signaled by
 * SC_OK with out->kind == SC_TOKEN_ERROR or SC_TOKEN_EOF, or by a
 * non SC_OK status; the engine then diagnoses the invalid paste.
 */
typedef SC_Status (*SC_RelexFn)(void *user, SC_String spelling, SC_Token *out);

/* ---- macro table ------------------------------------------------------ */

typedef struct SC_MacroTable SC_MacroTable;

/*
 * Creates a macro table over the caller's interner instance
 * (src/interner.h). The interner MUST be created first and MUST
 * outlive the table and every expander bound to it; the table does
 * not own the interner. Returns NULL on invalid argument or arena
 * failure.
 */
SC_MacroTable *sc_macro_table_create(SC_Interner *interner);
void sc_macro_table_destroy(SC_MacroTable *table);

/*
 * Defines a macro from its replacement list token stream (C23
 * 6.10.5). The stream delivers the tokens AFTER the parameter list
 * of the #define; the engine stops at the first BOL token or EOF
 * and hands that terminating token back through *terminator so the
 * core can continue its directive loop without pulling it twice.
 *
 * name_spelling is interned by this call. params/param_count carry
 * the interned parameter IDs the core collected (params == NULL and
 * param_count == 0 for an object like macro); function_like MUST
 * match whether the core saw '(' after the name.
 *
 * spell resolves the bytes of non identifier tokens (the engine
 * copies each once into the macro spelling arena) and of identifier
 * tokens whose value is 0 (the engine interns those spellings).
 *
 * Validation performed (C23 6.10.5 constraints):
 *   - in a function like macro, # MUST be followed by a parameter;
 *   - ## MUST NOT be the first or last token of the list;
 *   - a # in an OBJECT like macro is undefined behavior per C23;
 *     this implementation diagnoses it as an error;
 *   - redefining a macro is allowed only when the new definition is
 *     token identical to the old one (C23 6.10.5p2); identifiers
 *     compare by interner ID, all other tokens by spelling bytes,
 *     kinds, flags, and parameter positions; a non identical
 *     redefinition is an error and the original is kept.
 *
 * Returns SC_OK, SC_ERROR after a diagnostic for the violations
 * above, or a resource status (SC_LIMIT_EXCEEDED, SC_OUT_OF_MEMORY).
 * A failed define leaves no partial body in the table.
 */
SC_Status sc_macro_define_from_stream(
    SC_MacroTable *table,
    SC_String name_spelling,
    bool function_like,
    const uint32_t *params,
    uint32_t param_count,
    SC_MacroTokenSource source,
    void *source_user,
    SC_SpellingFn spell,
    void *spell_user,
    SC_Token *terminator);

/*
 * Looks up a macro by interner ID. Returns NULL when absent.
 * Lookup MUST NOT allocate: it is a single hash probe.
 */
const SC_MacroRecord *sc_macro_lookup(const SC_MacroTable *table,
                                      uint32_t name_id);

/* Undefines by interner ID. SC_ERROR when no such macro exists. */
SC_Status sc_macro_undef(SC_MacroTable *table, uint32_t name_id);

/* Number of currently defined macros. */
size_t sc_macro_count(const SC_MacroTable *table);

/*
 * Copies one spelling into the macro spelling arena (translation
 * unit lifetime) and returns its offset. Used by the expander for
 * stringize and paste results that may outlive the scratch arena.
 * Returns false on uint32 spelling stream offset space exhaustion
 * or arena failure; no byte ceiling exists (wave 3 memory
 * checkpoint removed the former 4096 byte bound).
 */
bool sc_macro_intern_spelling(SC_MacroTable *table, SC_String spelling,
                              uint32_t *offset);

/*
 * Borrows the spelling bytes at [offset, offset + length) of the
 * table spelling stream. Offsets resolve through a block origin
 * ledger inside the table: the spelling arena maps new non adjacent
 * blocks when one fills, and byte offsets remain valid across those
 * block boundaries for the whole table lifetime (the view is
 * borrowed and valid until sc_macro_table_destroy). This is the
 * resolution side of output tokens with file_id == SC_MACRO_FILE_ID
 * whose bytes are not identifiers, and of offsets produced by
 * sc_macro_intern_spelling. Caller contract: the range was produced
 * by this table. Offset 0 is the anchor byte of the stream and is
 * rejected as an empty view.
 */
SC_String sc_macro_table_view(const SC_MacroTable *table, uint32_t offset,
                              uint32_t length);

/* ---- expansion driver -------------------------------------------------- */

typedef struct SC_MacroExpander SC_MacroExpander;

/*
 * Creates an expander bound to a table, a source stream, and the
 * spelling and relex resolvers. The relex callback is required for
 * ## pasting; when relex == NULL a paste that needs it is diagnosed
 * as "pasting forms an invalid token". The expander MUST be
 * destroyed before the table and the interner.
 */
SC_MacroExpander *sc_macro_expand_create(
    SC_MacroTable *table,
    SC_MacroTokenSource source,
    void *source_user,
    SC_SpellingFn spell,
    void *spell_user,
    SC_RelexFn relex,
    void *relex_user);

void sc_macro_expand_destroy(SC_MacroExpander *expander);

/*
 * PUSH/PULL PROTOCOL (for the preprocessor core; read fully).
 *
 * The core never pushes a token INTO the engine. The engine PULLS
 * from the source callback supplied at create time, and the core
 * PULLS one expanded token per call:
 *
 *   SOURCE SIDE (core to engine), SC_MacroTokenSource:
 *     - The engine calls source(source_user, &tok) exactly once per
 *       token it consumes, in stream order.
 *     - The callback MUST deliver the next token and SC_OK, deliver
 *       SC_TOKEN_EOF (repeated forever) at stream end, and never
 *       skip or replay tokens. The engine consumes every token it
 *       pulled, including the '(' and the closing ')' of an argument
 *       list; it never asks for a token twice.
 *     - Identifier tokens SHOULD carry token.value = interner ID
 *       (this protocol section); when value is 0 the engine interns
 *       the spelling itself through the spell resolver.
 *     - The engine treats BOL like any flag; directive recognition
 *       stays entirely in the core.
 *
 *   SPELLING SIDE, SC_SpellingFn:
 *     - The engine resolves the bytes of a source token through
 *       spell(spell_user, &tok) whenever it must keep them
 *       (interning, macro body copy, stringize, paste). The core
 *       MUST keep the mapping live until the stream ends.
 *
 *   OUTPUT SIDE (engine to core):
 *     sc_macro_expand_next(expander, out) delivers exactly one
 *     fully expanded token per call:
 *     - SC_OK, out->kind != SC_TOKEN_EOF: a real token.
 *     - SC_OK, out->kind == SC_TOKEN_EOF: the stream ended; later
 *       calls keep returning EOF.
 *     - SC_ERROR: an expansion error was already diagnosed through
 *       sc_diag_emit (wrong argument count, invalid paste, bad
 *       stringize operand, nesting limit). *out holds
 *       SC_TOKEN_ERROR; the engine resynchronizes on later calls.
 *     - SC_OUT_OF_MEMORY/SC_LIMIT_EXCEEDED: resource failure; the
 *       status is sticky and later calls return it unchanged.
 *
 *     KNOWN WAVE 2 RESTRICTION (deviation from C23 6.10.5, planned
 *     for wave 3): the wave 2 engine diagnoses a function like
 *     invocation whose '(' would arrive from the source stream
 *     after a replacement boundary ("function-like macro
 *     invocation across a replacement boundary is not supported",
 *     emitted through sc_diag_emit) and delivers the macro name
 *     unexpanded; conformant cross-stream collection of the name
 *     together with the following source tokens is planned for
 *     wave 3.
 *
 *   OUTPUT TOKEN FIELDS:
 *     - value: the interner ID for identifiers when known, else 0.
 *     - file_id/offset/length: for tokens straight from the source,
 *       the original source reference (unchanged). For tokens that
 *       originate inside a macro (body tokens, pasted and stringized
 *       tokens), file_id is SC_MACRO_FILE_ID and (offset, length)
 *       reference the macro spelling arena of the table; identifier
 *       spellings resolve through the interner ID in value instead.
 *     - flags: source tokens keep their flags including BOL; macro
 *       owned tokens carry PREFIXED/DIGRAPH from their body token
 *       and never BOL.
 *
 *   LIFETIME: the core MUST NOT retain a pointer into any spelling
 *   the engine reports; it copies through the interner or the table
 *   arena when it needs bytes beyond the call. The engine keeps no
 *   per expansion storage after the expansion's frames drain (the
 *   scratch arenas are rewound; documented in macro.c).
 */
SC_Status sc_macro_expand_next(SC_MacroExpander *expander, SC_Token *out);

#endif
