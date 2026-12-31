#ifndef SPACEYC_PREPROCESSOR_H
#define SPACEYC_PREPROCESSOR_H

#include "scstd/base.h"
#include "interner.h"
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
 * #line, the null directive ("#" alone), and #pragma once as a
 * documented implementation extension.
 * Recognized but unsupported: #elifdef, #elifndef, #warning,
 * #embed, #include_next, __has_include, __has_embed, #pragma
 * (other than once). Unsupported forms produce an explicit
 * diagnostic and never leak unexpanded directive text to the
 * parser (design section 2.2).
 *
 * Variadic macros, __VA_OPT__, and #embed are staged later and
 * MUST be diagnosed as unsupported, never silently accepted.
 *
 * Predefined macros (__FILE__, __LINE__, __STDC__, __STDC_VERSION__,
 * __STDC_HOSTED__) are outside the wave 2 contract (plan.md M2:
 * includes, object/function macros, conditionals) and are deferred
 * with an explicit plan entry; #line's optional file-name argument
 * is validated and recorded but has no observable consumer until
 * __FILE__ exists.
 */

typedef struct SC_Preprocessor SC_Preprocessor;

/*
 * Synthetic file id for tokens whose bytes live in the preprocessor's
 * own directive-line workspace (the `defined X` / `defined(X)` results
 * substituted before #if expression expansion). It must not collide
 * with real source-manager file ids (1..file_count; the wave 3
 * manager has no fixed capacity) nor SC_MACRO_FILE_ID.
 */
#define SC_PP_LINE_FILE_ID ((uint32_t)0xfffffffeu)

typedef struct {
    uint32_t file_id;       /* main translation-unit file, registered
                               in the process-wide source manager */
    SC_String path;         /* main file path, borrowed for the
                               preprocessor lifetime (used for the
                               quoted-include directory search and
                               sc_pp_locate); must remain valid until
                               sc_pp_destroy */
    const SC_Bytes *input;  /* main file mapping, owned by caller;
                               must stay mapped until sc_pp_destroy */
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
 * Three cases: a bare NAME defines the replacement "1"; NAME=
 * (empty value) defines an empty replacement; NAME=VALUE defines
 * VALUE. Applied in command-line order before preprocessing starts.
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
 * Resolves the spelling bytes of one output token (the -E writer and
 * later stages consume it). Source tokens slice their live mapping
 * (main file: the caller-owned mapping passed at create; includes:
 * mappings owned by the process source manager); macro owned tokens
 * (file_id == SC_MACRO_FILE_ID) read the macro table spelling arena
 * or, for identifiers, the interner. Those views borrow their backing
 * storage and remain valid until sc_pp_destroy (mappings are held
 * for the whole translation unit; interner and table live until
 * destroy).
 *
 * EXCEPTED: a source token whose spelling contains backslash newline
 * splices is served from a per-call exact-size allocation out of
 * the preprocessor's per-directive-line scratch arena (C23 phase 2
 * removal; the mapping itself is read-only, so the joined bytes
 * cannot be served in place). Such a view remains valid only until
 * the next sc_pp_spelling call OR the next sc_pp_next call on the
 * same preprocessor, whichever comes first: the scratch arena is
 * reset as directive lines end, and that reset is the real
 * invalidation event. (The wave 3 memory checkpoint replaced the
 * fixed 4096-byte window whose until-destroy promise was never
 * actually delivered for despliced views.) Callers consume one
 * spelling before the next pull or resolution; every current
 * consumer (the -E writer, diagnostics, directive operands, and
 * the macro engine's spelling callback, which copies the bytes it
 * must keep) does.
 */
SC_Status sc_pp_spelling(const SC_Preprocessor *pp, const SC_Token *token,
                         SC_String *out);

/*
 * Sums the preprocessor module's own two arenas (the long-lived
 * arena and the per directive line scratch) into the design 10.3
 * quantities. *used is occupied bytes (both arenas), *reserved is
 * mapped bytes, *peak is peak occupied bytes, *trimmed is bytes
 * returned to the OS. The scope is the preprocessor module only:
 * interner, macro table, and expander arenas belong to their
 * modules. Zeroed outputs on invalid arguments.
 */
void sc_pp_arena_stats(const SC_Preprocessor *pp, size_t *used,
                       size_t *reserved, size_t *peak, size_t *trimmed);

/*
 * True when the preprocessor is inside a skipped conditional group
 * (for #error-suppression testing). Exposed for tests only.
 */
bool sc_pp_in_skipped_group(const SC_Preprocessor *pp);

/*
 * Returns the borrowed identifier interner created by the
 * preprocessor start sequence (the first sc_pp_next call), or NULL
 * when pp is NULL, the preprocessor has not started, or the start
 * sequence failed. The interner is OWNED by the preprocessor and
 * dies with sc_pp_destroy; callers MUST NOT call sc_interner_create
 * or sc_interner_destroy on it.
 *
 * Contract extension recorded for milestone M4: the parser needs the
 * interned identifier ids' spelling service (src/interner.h) and
 * must not create a second interner, because the interner recycles
 * the process singleton and a create would destroy the live
 * preprocessor state (macro names, pending identifier ids).
 */
SC_Interner *sc_pp_interner(SC_Preprocessor *pp);

#endif
