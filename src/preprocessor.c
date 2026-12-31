#include "preprocessor.h"

#include "interner.h"
#include "lexer.h"
#include "macro.h"
#include "pp_expr.h"
#include "source.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/memory.h"
#include "scstd/string.h"

#include <stddef.h>
/*
 * Streaming preprocessor core (design sections 2.2 and 3.2; C23
 * 6.10; plan.md milestone M2).
 *
 * ============ SINGLE INSTANCE PATTERN =================================
 *
 * One preprocessor instance exists per process, exactly like the
 * lexer, the source manager, the interner, the macro table, and the
 * macro expander: each of those modules is a static struct plus a
 * live flag whose handle is a cast pointer. sc_pp_create returns
 * &sc_pp_instance cast to the opaque handle; every public entry point
 * validates the handle for NULL and then works on the static state.
 * Creating while live releases the previous state first (the
 * interner.c discipline) so sequential translation units and repeated
 * test runs do not leak state. No threading exists in this pipeline.
 *
 * ============ ARENA LIFETIME TABLE (macro.h PUSH/PULL protocol) =====================
 *
 * SC_PpState owns TWO arenas:
 *
 *   pp->arena      (long lived, whole translation unit)
 *     - include search paths: copied bytes, because the caller may
 *       free its argv as soon as the compile call returns (copy once
 *       decision; borrow would be legal but not provable here);
 *     - queued CLI defines and undefs: copied bytes, same reason. A
 *       queued define encodes the "-D NAME" form as
 *       replacement.data == NULL (replacement "1"); an empty
 *       "-D NAME=" keeps a non NULL, zero length slice;
 *     - include stack records: lexer snapshots (plain values),
 *       manager file ids, and resolved path copies (the resolved
 *       path must stay comparable against the pragma once set for
 *       the whole unit);
 *     - the include file table: file id to SC_Bytes values. The
 *       mappings themselves are owned by the process wide source
 *       manager singleton and are never unmapped by the pp;
 *     - the conditional inclusion stack: input nesting
 *       proportional, growable, never a fixed depth ceiling
 *       (design 3.6);
 *     - #line adjustment records: per file chains kept until destroy
 *       because sc_pp_locate may be asked about any earlier offset
 *       of any file at any later time (same reason as the file
 *       table);
 *     - #line filename copies: recorded but unconsumed in wave 2.
 *
 *   pp->scratch    (one directive line at a time)
 *     - the buffered #if/#elif logical line token array;
 *     - angle include header name joins and include candidate
 *       paths;
 *     - built diagnostic text ("cannot open include file: <name>");
 *     - exact size DESPLICED spelling views (sc_pp_desplice; the
 *       wave 3 memory checkpoint replaced the fixed 4096 byte
 *       window here). Each view is valid until the next spelling
 *       request (preprocessor.h contract) and every consumer drains
 *       one view before the next request, so the per directive line
 *       rewind stays compatible. ## relex inputs need no pp storage
 *       at all: the engine's join bytes are consumed in place
 *       (macro.h SC_RelexFn contract);
 *     - #define parameter arrays and CLI define token arrays while
 *       those calls are in flight.
 *   The scratch arena is reset after every directive line (and once
 *   more inside the #if dance), so pp scratch never grows with
 *   translation unit length. Nothing whose lifetime crosses a
 *   directive boundary may live here; every handler copies what must
 *   survive (resolved paths, #line filenames) into pp->arena first.
 *
 * ============ KEEP MAPPINGS UNTIL DESTROY (storage decision) ==========
 *
 * Design section 2.2 allows a header mapping to be released once its
 * active tokens are consumed. Wave 2 deliberately does NOT take that
 * option: include mappings stay mapped until sc_pp_destroy. Both pp
 * services are translation unit wide by contract: sc_pp_spelling may
 * be asked for the spelling of any token delivered earlier (tokens
 * keep (file_id, offset, length) referencing their mapping), and
 * sc_pp_locate may be asked for the position of any offset in any
 * previously seen file (diagnostics, #line bookkeeping). Unmapping
 * early would dangle those views. The mappings are owned by the
 * source manager singleton; sc_pp_destroy therefore does NOT unmap
 * anything individually, it only drops the file table (the manager,
 * owned by the compiler driver, unmaps at its own destroy).
 *
 * ============ THE QUIESCENCE INVARIANT AND THE #if DANCE ==============
 *
 * The expansion engine (macro.c) calls the pp source callback
 * (sc_pp_core_source) ONLY while it holds no per expansion state:
 *   - sc_macro_source_pull and sc_macro_source_peek call the source
 *     only when the pending slot is empty, and both are reached only
 *     from step 2 of sc_macro_expand_next, which runs only when the
 *     work stack has fully drained (all frames popped, scratch arena
 *     reset), or from sc_macro_collect_args, which runs before any
 *     frame of the new invocation is pushed;
 *   - therefore the callback is entered with an empty stack and an
 *     empty pending slot: the engine holds nothing that a destroy and
 *     recreate would lose.
 * This is the QUIESCENCE INVARIANT. It licenses the #if dance: while
 * inside the source callback, the pp destroys the main expander,
 * creates a temporary expander over the buffered directive line,
 * evaluates the controlling expression, destroys the temporary, re
 * creates the main expander from the stored creation arguments, and
 * rewinds the line scratch. The sc_macro_expand_next frame that is
 * re entered after the callback returns reads the fresh static
 * instance (its address never changes) and processes the token the
 * callback returns as a brand new source token at quiescence. The one
 * exception (argument collection keeps a partially built array in the
 * engine scratch) is excluded from directive execution by the guard
 * documented below.
 *
 * ============ DIRECTIVE RECOGNITION RULE ==============================
 *
 * Directives are recognized ONLY as '#' tokens carrying
 * SC_TOKEN_FLAG_BOL that arrive straight from the lexer, BEFORE any
 * macro expansion. A '#' produced by macro expansion never carries
 * BOL (the engine strips BOL from macro owned output, macro.c
 * sc_macro_emit_owned), so an expansion can never masquerade as a
 * directive; C23's undefined "directive built by expansion" case is
 * excluded by construction. A '#' at mid line (no BOL) is an ordinary
 * token and flows to the parser unchanged.
 *
 * Directive names: after '#', the next token must be an identifier,
 * or one of the two C keywords whose spellings are directive names
 * ("if", "else"; keywords are token kinds, design 2.1, so #if and
 * #else arrive as SC_TOKEN_KW_IF / SC_TOKEN_KW_ELSE). Names match on
 * spelling bytes. Anything else, or an unmatched name, is diagnosed
 * as "invalid preprocessing directive". '#' alone before the line end
 * is the null directive and is valid.
 *
 * ============ THE MACRO ARGUMENT DIRECTIVE GUARD =======================
 *
 * The quiescence invariant has ONE exception the pp must handle
 * itself: during sc_macro_collect_args the engine has no frames, but
 * its scratch arena holds the partially collected argument array. The
 * #if dance destroys that arena, so a directive executed inside an
 * argument list would corrupt live engine state (C23 6.10.3p11
 * makes directive sequences inside macro arguments undefined, but
 * this compiler must fail cleanly, never crash).
 *
 * The pp therefore mirrors argument collection itself, exactly: every
 * token handed to the engine passes through sc_pp_core_source, so
 * the pp mirrors the engine's own step 2 rule: when it hands out an
 * identifier that names a function like macro, it arms a one token
 * latch; if the very next token handed out is '(' the engine has
 * necessarily started an argument collection (at source pull time the
 * engine stack is empty, so no macro is blue painted, and a function
 * like name followed by '(' from the source always collects). The pp
 * then counts parentheses until the matching ')' closes the
 * collection. While that count is open, a BOL '#' is diagnosed as
 * unsupported and its line is consumed without execution. The mirror
 * is exact in both directions: the engine only collects after the pp
 * handed it name+'(' from the source, and the pp only opens its count
 * for a sequence that always collects. Frame side invocations pull
 * from owned tokens and never reach this callback, and no macro can
 * be blue painted at a source pull because blue paint exists only
 * while frames are live.
 *
 * ============ C23 DEVIATIONS AND DEFERRALS (wave 2) ===================
 *
 *   - Predefined macros (__FILE__, __LINE__, __STDC__,
 *     __STDC_VERSION__, __STDC_HOSTED__) are deferred with an
 *     explicit plan entry (preprocessor.h banner).
 *   - #error joins the raw, unexpanded spellings of its line,
 *     separated by single spaces, in a 256 byte buffer; text beyond
 *     255 bytes is truncated (documented implementation choice).
 *   - Macro generated include header names (the first token after
 *     #include is neither a string literal nor '<') are diagnosed as
 *     unsupported, never silently expanded.
 *   - #pragma once identifies files by RESOLVED PATH BYTES with no
 *     canonicalization: "dir/x.h" and "dir/./x.h" are distinct files
 *     for the once set (documented limitation).
 *   - #line's optional filename is validated and recorded but has no
 *     observable consumer until __FILE__ exists (documented
 *     deferral).
 *   - #elifdef, #elifndef, #warning, #embed, #include_next,
 *     __has_include, and __has_embed as directive names, variadic
 *     macro definitions, and every #pragma other than "#pragma once"
 *     are recognized and diagnosed as unsupported, never silently
 *     accepted.
 *   - Directive locations in diagnostics come from sc_source_locate
 *     (physical lines); #line adjustments apply to sc_pp_locate only.
 *   - An include whose registration succeeded but whose mapping
 *     failed keeps its consumed source manager file id; a source
 *     manager registration resource failure is reported as a loud
 *     diagnostic (the wave 3 manager grows its file records without
 *     a fixed capacity, so exhaustion is a hard resource failure).
 *   - Include candidates longer than SC_PP_MAX_PATH (the kernel
 *     PATH_MAX class bound for include path candidate names) are
 *     treated as nonexistent: a name that long is not a viable
 *     filesystem name. A header NAME longer than that bound is
 *     diagnosed as too long. Nothing is silently truncated.
 *   - sc_pp_error_count counts every diagnostic the pp core emits
 *     plus the already diagnosed failures it observes in its own
 *     directive processing (a rejected #define engine call, an
 *     invalid controlling expression); lexer, engine, and evaluator
 *     diagnostics are additionally visible through sc_diag's own
 *     global counters.
 *
 * ============ PROTOCOL SUMMARY ========================================
 *
 * sc_pp_next pulls sc_macro_expand_next. The engine pulls tokens
 * through sc_pp_core_source, which pulls the ACTIVE lexer (the main
 * file or the top include), executes directives at BOL '#', and
 * hands back one token per call with BOL flags preserved (macro.h
 * source contract). Directive implementations consume their whole
 * logical line and hand the terminating BOL/EOF token back to the
 * same loop (the hand back protocol sc_macro_define_from_stream
 * uses), except #include, which snapshots the includer right after
 * the header name, switches the active lexer, and consumes the
 * includer's line tail after the include file reaches EOF.
 *
 * No stdio, no malloc, no VLA, no input controlled host recursion:
 * includes, conditionals, and macro expansion are iterative with
 * explicit arena grown stacks (design 3.6). All size arithmetic is
 * checked; every loop is bounded by a documented invariant.
 */

/* ---- operational bounds (fixed algorithmic limits) -------------------- */

#define SC_PP_MAX_INCLUDE_DEPTH 200u /* loud include nesting resource guard */
/*
 * SC_PP_MAX_PATH is the kernel PATH_MAX class bound for include
 * path CANDIDATE NAMES: the pp joins directory and header bytes
 * into candidate strings it hands to the filesystem, and a name
 * past the OS path limit is not openable. It is a filesystem name
 * bound, not a source manager capacity (the wave 3 manager grows
 * its file records without a fixed count); the candidate buffer
 * itself is a per directive line pp->scratch allocation
 * (sc_pp_handle_include).
 */
#define SC_PP_MAX_PATH 4096u
#define SC_PP_ERROR_MSG_MAX 256u     /* #error raw message buffer */
#define SC_PP_DIRECTIVE_MSG_MAX 64u  /* "'#<name>' is not supported" buffer */
#define SC_PP_LINE_MAX 2147483647u   /* C23 line number upper bound */
#define SC_PP_CLI_NAME_MAX 1024u     /* command line macro name sanity bound */

/* ---- records ----------------------------------------------------------- */

typedef struct {
    SC_LexerSnapshot snapshot; /* includer's suspended lexer state */
    uint32_t file_id;          /* the INCLUDED file's manager id */
    SC_String path;            /* resolved path, pp->arena bytes */
} SC_PpInclude;

typedef struct {
    uint32_t file_id;
    SC_Bytes bytes; /* mapping value; the mapping is manager owned */
} SC_PpFile;

typedef struct {
    uint32_t file_id;     /* file the directive appeared in */
    uint64_t name_offset; /* directive NAME token (diagnostics) */
    bool parent_skip;      /* enclosing state was skipping */
    bool taken;            /* some branch of the group was taken */
    bool seen_else;        /* #else already processed */
    bool active;            /* current branch is included now */
} SC_PpCond;

typedef struct {
    uint32_t file_id;      /* file the directive appeared in */
    uint64_t hash_offset;  /* '#' byte offset (adjustment point) */
    int64_t delta;         /* N - physical line of the FOLLOWING line */
    SC_String filename;    /* pp->arena bytes; {NULL,0} when absent */
} SC_PpLineAdj;

typedef struct {
    SC_String name;
    SC_String replacement;
    bool has_replacement; /* false: the "-D NAME" form (no '=' was
                             present; the replacement is "1"); true:
                             an explicit replacement, possibly empty
                             ("NAME="). The flag survives the copy,
                             unlike a data==NULL sentinel. */
} SC_PpCliDefine;

/* ---- state ------------------------------------------------------------- */

typedef struct SC_PpState {
    /* borrowed from the caller (preprocessor.h input contract) */
    SC_PreprocessorInput input;
    SC_Bytes main_bytes;       /* main mapping; empty file safe view */
    SC_SourceManager *mgr;     /* process wide singleton, cached here */

    /* services created by the start sequence; destroy order is
     * expander -> table -> interner (macro.h contract) */
    SC_Interner *interner;
    SC_MacroTable *table;
    SC_MacroExpander *expander;    /* main expander handle */
    SC_MacroExpander *line_expander; /* temporary expander during #if */
    SC_Lexer *lexer;                /* active lexer handle */

    SC_Arena arena;   /* long lived storage (banner table) */
    SC_Arena scratch;
    /*
     * Wave 3 memory checkpoint: the two fixed 4096 byte windows
     * this state used to pin (a ## relex copy window and a desplice
     * join window, together 8 KiB of the ~9 KiB singleton) are
     * ELIMINATED, dropping the singleton to ~600 B (measured
     * sizeof; review board W3C3-R5 F3). Design section
     * 4 still permits fixed algorithmic windows in general, but the
     * honest decision here was that both windows copied bytes the
     * caller already guarantees, so copying bought nothing:
     *   - ## relex inputs are the engine's join bytes, guaranteed
     *     for the duration of the relex callback (macro.h SC_RelexFn
     *     contract); the transient lexer reads the slice in place;
     *   - despliced spellings are exact size, per call allocations
     *     from pp->scratch (sc_pp_desplice), never resident state.
     */

    /* configuration queues (pp->arena) */
    SC_String *include_paths;
    size_t include_path_count;
    size_t include_path_capacity;
    SC_PpCliDefine *cli_defines;
    size_t cli_define_count;
    size_t cli_define_capacity;
    SC_String *cli_undefs;
    size_t cli_undef_count;
    size_t cli_undef_capacity;

    /* runtime structures (pp->arena) */
    SC_PpInclude *includes;
    size_t include_count;
    size_t include_capacity;
    SC_PpFile *files;
    size_t file_count;
    size_t file_capacity;
    SC_PpCond *conds;
    size_t cond_count;
    size_t cond_capacity;
    SC_PpLineAdj *adjs;
    size_t adj_count;
    size_t adj_capacity;
    SC_String *once_set; /* resolved path views, exact compare */
    size_t once_count;
    size_t once_capacity;

    /* #if line source state (scratch lifetime) */
    const SC_Token *line_tokens;
    size_t line_count;
    size_t line_cursor;

    /* #define body stream slots */
    SC_Token define_pushback;
    bool define_pushback_valid;
    SC_Token define_last; /* last token sc_pp_lexer_source delivered */

    /* macro argument collection mirror (banner guard) */
    bool func_macro_latch;
    bool arg_collecting;
    uint32_t arg_paren_depth;

    uint32_t error_count; /* diagnostics the pp core emitted/observed */
    uint32_t token_count; /* non EOF tokens delivered */
    bool started;
    bool eof_sticky;
    bool live;
    SC_Status fatal; /* sticky resource failure */
} SC_PpState;

static SC_PpState sc_pp_instance;

/*
 * Storage-reuse note (ACS 34): the two byte static below is the
 * backing storage for EVERY `defined X` result token
 * (SC_PP_LINE_FILE_ID), sliced at offset 0 ('1') and offset 1 ('0')
 * for the whole unit. The one byte buffer substitutes for the
 * {NULL, 0} mapping of an empty file so the wave 1 lexer (which
 * rejects a NULL input pointer) can lex empty sources; one buffer
 * serves both roles for the process lifetime.
 */
static const char sc_pp_defined_digits[2] = { '1', '0' };
static const char sc_pp_empty_file_bytes[1] = { '\0' };

static SC_Status sc_pp_core_source(void *user, SC_Token *out);

/* ---- small helpers ------------------------------------------------------ */

static size_t sc_pp_cstr_len(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String sc_pp_cstr(const char *s)
{
    SC_String view;
    view.data = s;
    view.length = sc_pp_cstr_len(s);
    return view;
}

static SC_String sc_pp_empty_view(void)
{
    SC_String empty;
    empty.data = NULL;
    empty.length = 0u;
    return empty;
}

static SC_Token sc_pp_eof_token(const SC_PpState *pp)
{
    SC_Token eof;
    eof.kind = SC_TOKEN_EOF;
    eof.flags = SC_TOKEN_FLAG_NONE;
    eof.value = 0u;
    eof.offset = 0u;
    eof.length = 0u;
    eof.file_id = pp->input.file_id;
    return eof;
}

static bool sc_pp_token_is_line_end(const SC_Token *tok)
{
    return tok->kind == (uint16_t)SC_TOKEN_EOF ||
           (tok->flags & SC_TOKEN_FLAG_BOL) != 0u;
}

/* Appends bytes into a bounded buffer, truncating safely. */
static size_t sc_pp_append_bytes(char *buffer, size_t capacity, size_t used,
                                 const char *data, size_t length)
{
    size_t i;
    for (i = 0u; i < length && used + 1u < capacity; ++i) {
        buffer[used] = data[i];
        used++;
    }
    return used;
}

static SC_SourceLocation sc_pp_location(const SC_PpState *pp, uint32_t file_id,
                                        uint64_t offset)
{
    SC_SourceLocation location;
    uint32_t line = 0u;
    uint32_t column = 0u;

    location.file_id = file_id;
    location.line = 0u;
    location.column = 0u;
    if (pp->mgr != NULL &&
        sc_source_locate(pp->mgr, file_id, offset, &line, &column) == SC_OK) {
        location.line = line;
        location.column = column;
    }
    return location;
}

/* Emits one ERROR diagnostic and counts it (sc_pp_error_count). */
static void sc_pp_emit(SC_PpState *pp, SC_SourceLocation location,
                       SC_String message)
{
    sc_diag_emit(SC_DIAG_ERROR, location, message);
    pp->error_count++;
}

static void sc_pp_diag_token(SC_PpState *pp, const SC_Token *at,
                             const char *message)
{
    sc_pp_emit(pp, sc_pp_location(pp, at->file_id, at->offset),
               sc_pp_cstr(message));
}

static void sc_pp_diag_offset(SC_PpState *pp, uint32_t file_id,
                              uint64_t offset, const char *message)
{
    sc_pp_emit(pp, sc_pp_location(pp, file_id, offset),
               sc_pp_cstr(message));
}

static void sc_pp_diag_no_location(SC_PpState *pp, const char *message)
{
    SC_SourceLocation location;
    location.file_id = pp->input.file_id;
    location.line = 0u;
    location.column = 0u;
    sc_pp_emit(pp, location, sc_pp_cstr(message));
}

static void sc_pp_diag_message_token(SC_PpState *pp, const SC_Token *at,
                                     SC_String message)
{
    sc_pp_emit(pp, sc_pp_location(pp, at->file_id, at->offset), message);
}

/*
 * Grows an arena array by doubling with checked arithmetic. needed is
 * the live element count (the contents are copied to the new array;
 * the old array stays dead in the arena until the next reset).
 */
static SC_Status sc_pp_grow_array(SC_Arena *arena, size_t elem_size,
                                  size_t align, size_t needed,
                                  size_t *capacity, void **array)
{
    size_t new_capacity;
    size_t new_bytes;
    void *new_array;

    if (*capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = *capacity == 0u ? (size_t)8u : *capacity << 1u;
    if (!sc_checked_mul(new_capacity, elem_size, &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_array = sc_arena_alloc(arena, new_bytes, align);
    if (new_array == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    if (needed != 0u) {
        sc_memcpy(new_array, *array, needed * elem_size);
    }
    *array = new_array;
    *capacity = new_capacity;
    return SC_OK;
}

/* Copies bytes into pp->arena (copy once lifetime, banner table). */
static SC_Status sc_pp_copy_string(SC_PpState *pp, SC_String view,
                                   SC_String *out)
{
    char *copy;

    *out = sc_pp_empty_view();
    if (view.length == 0u) {
        return SC_OK; /* empty slices stay empty; data stays NULL */
    }
    copy = (char *)sc_arena_alloc(&pp->arena, view.length, 1u);
    if (copy == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    sc_memcpy(copy, view.data, view.length);
    out->data = copy;
    out->length = view.length;
    return SC_OK;
}

/* ---- spelling resolution ------------------------------------------------- */

/*
 * Universal spelling resolver: the engine's core resolver, the #if
 * line resolver, the pp_expr spell callback, and the public
 * sc_pp_spelling all route here. Classification by file_id:
 *   - the main file: slice pp->main_bytes;
 *   - an include: linear scan of the file table (bounded by the
 *     source manager's registered file records);
 *   - SC_PP_LINE_FILE_ID: the `defined` result buffer;
 *   - SC_MACRO_FILE_ID: identifiers through the interner, everything
 *     else through the macro table spelling arena.
 * An unresolvable request yields {NULL, 0}; callers decide whether
 * that is an error. Slice bounds are checked against the mapping.
 */
/*
 * One desplice pass over view: skips backslash newline and
 * backslash carriage return newline splices, counts the KEPT bytes,
 * and copies them to out when out != NULL. Both the counting pass
 * and the copy pass of sc_pp_desplice run through this single
 * scanner so the allocated size and the copied size cannot drift
 * apart (the second pass writes exactly what the first counted).
 */
static size_t sc_pp_desplice_pass(SC_String view, char *out)
{
    size_t i;
    size_t used = 0u;

    for (i = 0u; i < view.length;) {
        if (view.data[i] == (char)'\\' && i + 1u < view.length &&
            view.data[i + 1u] == (char)'\n') {
            i += 2u; /* backslash newline */
            continue;
        }
        if (view.data[i] == (char)'\\' && i + 2u < view.length &&
            view.data[i + 1u] == (char)'\r' &&
            view.data[i + 2u] == (char)'\n') {
            i += 3u; /* backslash carriage return newline */
            continue;
        }
        if (out != NULL) {
            out[used] = view.data[i];
        }
        ++used;
        ++i;
    }
    return used;
}

/*
 * Returns the LOGICAL spelling of a mapping slice: backslash newline
 * splices are removed per C23 phase 2, because directive names,
 * macro names, operands, and body spellings are all compared and
 * stored in their spliced (joined) form. Fast path: a slice with no
 * backslash is returned directly (no copy; the mapping stays live
 * for the whole unit). A slice with splices is served from a per
 * call EXACT SIZE pp->scratch allocation:
 *
 *   Wave 3 memory checkpoint: this used to copy into a fixed 4096
 *   byte state window and serve the raw SPLICED slice for longer
 *   spellings, silently comparing and storing unjoined bytes (wrong
 *   semantics) while pinning 4 KiB in the singleton. Despliced
 *   spellings of ANY length are now served exactly.
 *
 * Exact two pass (ACS 16.1: work proportional to the slice, no
 * slack): the counting pass computes the joined length with the
 * SAME splice recognition as the copy pass (the shared scanner
 * above), the allocation is exactly that many bytes, and the copy
 * pass fills it. The one pass upper bound alternative (allocate
 * view.length, since desplicing only removes bytes, and return the
 * trimmed view) was rejected: the exact size costs one cheap
 * rescan and keeps scratch occupation honest; either way the per
 * directive line rewind bounds accumulation.
 *
 * View validity: until the next sc_pp_spelling call OR the next
 * sc_pp_next call, whichever comes first (frozen preprocessor.h
 * contract; review board W3C3-R3 F1): the scratch arena resets as
 * directive lines end, and that reset is the real invalidation
 * event. This is compatible because every consumer (the -E writer,
 * diagnostics, directive operands, and the macro engine's
 * SC_SpellingFn, which copies the bytes it must keep before the
 * next pull) consumes each view before requesting the next
 * spelling or pulling the next token.
 *
 * Failure protocol: arena exhaustion must NOT fall back to the raw
 * spliced slice (that would silently compare and store spliced
 * bytes, the exact wrong semantics the window fallback had). The
 * sticky fatal latch is set to SC_OUT_OF_MEMORY like every other
 * resource failure in this module, and the documented unresolvable
 * view {NULL, 0} is returned; callers decide (the public spelling
 * service reports the empty view; the -E drain classifies the
 * failure through one follow-up pull that observes the latch, and
 * later sc_pp_next calls end the unit loudly either way).
 */
static SC_String sc_pp_desplice(SC_PpState *pp, SC_String view)
{
    size_t i;
    size_t backslashes = 0u;
    size_t joined;
    char *joined_bytes;

    if (view.data == NULL) {
        return view;
    }
    for (i = 0u; i < view.length; ++i) {
        if (view.data[i] == (char)'\\') {
            ++backslashes;
        }
    }
    if (backslashes == 0u) {
        return view; /* fast path: nothing to join */
    }
    joined = sc_pp_desplice_pass(view, NULL);
    if (joined == 0u) {
        /* Every byte of the slice is a splice pair: the joined
         * spelling is empty, so there are no bytes to serve. A real
         * token always keeps at least one byte (phase 3 produces no
         * empty token); defensive only, and NOT a fatal path. */
        return sc_pp_empty_view();
    }
    joined_bytes = (char *)sc_arena_alloc(&pp->scratch, joined, 1u);
    if (joined_bytes == NULL) {
        pp->fatal = SC_OUT_OF_MEMORY; /* sticky, like every fatal path */
        return sc_pp_empty_view();    /* {NULL, 0}: callers decide */
    }
    /* Writes exactly `joined` bytes (same scanner, same view). */
    (void)sc_pp_desplice_pass(view, joined_bytes);
    view.data = joined_bytes;
    view.length = joined;
    return view;
}

static SC_String sc_pp_spell_of(SC_PpState *pp, const SC_Token *tok)
{
    SC_String view = sc_pp_empty_view();
    const SC_Bytes *bytes = NULL;
    uint64_t end;

    if (tok->file_id == pp->input.file_id) {
        bytes = &pp->main_bytes;
    } else if (tok->file_id == SC_PP_LINE_FILE_ID) {
        if (tok->offset <= 1u) {
            view.data = &sc_pp_defined_digits[tok->offset];
            view.length = tok->length;
        }
        return view;
    } else if (tok->file_id == SC_MACRO_FILE_ID) {
        if (tok->kind == (uint16_t)SC_TOKEN_IDENTIFIER && tok->value != 0u &&
            pp->interner != NULL) {
            return sc_interner_spelling(pp->interner, (uint32_t)tok->value);
        }
        if (pp->table != NULL) {
            return sc_macro_table_view(pp->table, (uint32_t)tok->offset,
                                       tok->length);
        }
        return view;
    } else {
        size_t i;
        for (i = 0u; i < pp->file_count; ++i) {
            if (pp->files[i].file_id == tok->file_id) {
                bytes = &pp->files[i].bytes;
                break;
            }
        }
    }

    if (bytes == NULL) {
        return view;
    }
    if ((uint64_t)tok->offset > (uint64_t)bytes->length) {
        return view;
    }
    end = (uint64_t)tok->offset + (uint64_t)tok->length;
    if (end > (uint64_t)bytes->length) {
        return view;
    }
    view.data = (const char *)bytes->data + tok->offset;
    view.length = tok->length;
    return sc_pp_desplice(pp, view);
}

/*
 * Whole mapping accessor for (file_id) classification: the main file
 * and the include records. NULL when the id is synthetic or unknown.
 */
static const SC_Bytes *sc_pp_mapping_of(const SC_PpState *pp,
                                       uint32_t file_id)
{
    size_t i;

    if (file_id == pp->input.file_id) {
        return &pp->main_bytes;
    }
    for (i = 0u; i < pp->file_count; ++i) {
        if (pp->files[i].file_id == file_id) {
            return &pp->files[i].bytes;
        }
    }
    return NULL;
}

/*
 * C23 6.10.5 lparen rule: a #define is function like only when the
 * '(' IMMEDIATELY follows the macro name in the spliced byte stream.
 * The lexer drops whitespace, so adjacency is decided here from the
 * live mapping: the bytes between the name end and the '(' must be
 * empty or consist solely of backslash newline splices (phase 2
 * joins those before directive processing, so a spliced name '('
 * pair is still adjacent). Whitespace or a comment between the
 * tokens makes the macro object like.
 */
static bool sc_pp_tokens_adjacent(const SC_PpState *pp,
                                  const SC_Token *left,
                                  const SC_Token *right)
{
    const SC_Bytes *mapping;
    uint64_t pos;
    uint64_t end;

    if (left->file_id != right->file_id ||
        right->offset < left->offset + (uint64_t)left->length) {
        return false;
    }
    mapping = sc_pp_mapping_of(pp, left->file_id);
    if (mapping == NULL) {
        return false; /* synthetic token: adjacency is undecidable */
    }
    pos = left->offset + (uint64_t)left->length;
    end = right->offset;
    if (end > (uint64_t)mapping->length) {
        return false;
    }
    while (pos < end) {
        const unsigned char *bytes = (const unsigned char *)mapping->data;
        if (bytes[pos] == (unsigned char)'\\' && pos + 1u < end) {
            unsigned char c1 = bytes[pos + 1u];
            if (c1 == (unsigned char)'\n') {
                pos += 2u; /* \\ \\n splice */
                continue;
            }
            if (c1 == (unsigned char)'\r' && pos + 2u < end &&
                bytes[pos + 2u] == (unsigned char)'\n') {
                pos += 3u; /* \\ \\r \\n splice */
                continue;
            }
        }
        return false; /* any other byte breaks adjacency */
    }
    return true;
}

/* SC_SpellingFn for the main expander and the #define stream. */
static SC_String sc_pp_core_spell(void *user, const SC_Token *token)
{
    return sc_pp_spell_of((SC_PpState *)user, token);
}

/* SC_PpSpellingFn for the #if line (same classification). */
static SC_String sc_pp_line_spell(void *user, const SC_Token *token)
{
    return sc_pp_spell_of((SC_PpState *)user, token);
}

/* ---- conditional inclusion stack ---------------------------------------- */

/* True when the current branch of the innermost group is excluded. */
static bool sc_pp_skipping(const SC_PpState *pp)
{
    if (pp->cond_count == 0u) {
        return false;
    }
    return !pp->conds[pp->cond_count - 1u].active;
}

static SC_Status sc_pp_cond_push(SC_PpState *pp, const SC_Token *name,
                                 bool parent_skip, bool active)
{
    SC_Status status;

    if (pp->cond_count == pp->cond_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_PpCond),
                                  _Alignof(SC_PpCond), pp->cond_count,
                                  &pp->cond_capacity, (void **)&pp->conds);
        if (status != SC_OK) {
            return status;
        }
    }
    pp->conds[pp->cond_count].file_id = name->file_id;
    pp->conds[pp->cond_count].name_offset = name->offset;
    pp->conds[pp->cond_count].parent_skip = parent_skip;
    pp->conds[pp->cond_count].taken = active;
    pp->conds[pp->cond_count].seen_else = false;
    pp->conds[pp->cond_count].active = active;
    pp->cond_count++;
    return SC_OK;
}

/*
 * Reports and pops every conditional group still open in file_id
 * when that file's EOF is reached. Each iteration pops one record;
 * the loop terminates because cond_count decreases monotonically.
 */
static void sc_pp_report_unclosed(SC_PpState *pp, uint32_t file_id)
{
    while (pp->cond_count != 0u &&
           pp->conds[pp->cond_count - 1u].file_id == file_id) {
        SC_PpCond *top = &pp->conds[pp->cond_count - 1u];
        sc_pp_diag_offset(pp, top->file_id, top->name_offset,
                          "unterminated conditional group");
        pp->cond_count--;
    }
}

/* ---- pragma once set ------------------------------------------------------ */

static SC_Status sc_pp_once_add(SC_PpState *pp, SC_String path)
{
    size_t i;
    SC_Status status;

    for (i = 0u; i < pp->once_count; ++i) {
        if (sc_str_equal(pp->once_set[i], path)) {
            return SC_OK; /* already marked */
        }
    }
    if (pp->once_count == pp->once_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_String),
                                  _Alignof(SC_String), pp->once_count,
                                  &pp->once_capacity, (void **)&pp->once_set);
        if (status != SC_OK) {
            return status;
        }
    }
    /* The main file path is borrowed for the pp lifetime (header
     * contract); include paths live in pp->arena. No copy needed. */
    pp->once_set[pp->once_count] = path;
    pp->once_count++;
    return SC_OK;
}

static bool sc_pp_once_seen(const SC_PpState *pp, SC_String path)
{
    size_t i;
    for (i = 0u; i < pp->once_count; ++i) {
        if (sc_str_equal(pp->once_set[i], path)) {
            return true;
        }
    }
    return false;
}

/* ---- line consumption ------------------------------------------------------ */

/*
 * Consumes the active lexer to the end of the logical line. The
 * terminator (the first BOL token of the next line, or EOF) is
 * handed back through *term for the caller to re process.
 * Invariant: the lexer reaches BOL or EOF within finitely many
 * tokens because the input is finite and EOF repeats forever; no
 * other exit exists.
 */
static SC_Status sc_pp_consume_line(SC_PpState *pp, SC_Token *term)
{
    for (;;) {
        SC_Status status = sc_lexer_next(pp->lexer, term);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        if (sc_pp_token_is_line_end(term)) {
            return SC_OK;
        }
    }
}

/*
 * Directive syntax rule: operands end at the logical line end. When
 * another token follows the operand, one shared diagnostic covers
 * #undef, #ifdef, #ifndef, #else, #endif, and #line (C23 requires a
 * diagnostic for a violated syntax rule; the line is still consumed
 * so recovery continues). *term always receives the directive line's
 * terminator, exactly like sc_pp_consume_line.
 */
static SC_Status sc_pp_reject_extra_tokens(SC_PpState *pp,
                                           const char *directive,
                                           SC_Token *term)
{
    SC_Token probe;
    SC_Status status = sc_lexer_next(pp->lexer, &probe);

    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (!sc_pp_token_is_line_end(&probe)) {
        char message[96];
        size_t used = 0u;
        used = sc_pp_append_bytes(message, sizeof(message), used, "extra tokens after ",
                                  sc_pp_cstr_len("extra tokens after "));
        used = sc_pp_append_bytes(message, sizeof(message), used, directive,
                                  sc_pp_cstr_len(directive));
        {
            SC_String text;
            text.data = message;
            text.length = used;
            sc_pp_diag_message_token(pp, &probe, text);
        }
        return sc_pp_consume_line(pp, term);
    }
    *term = probe;
    return SC_OK;
}

/* ---- the macro argument collection mirror (banner guard) ------------------ */

/*
 * Updates the mirror for one token about to be handed to the engine.
 * Also implements the macro.h PUSH/PULL protocol rule for this module: identifiers are
 * interned here (one probe) and handed over with token.value set, so
 * the engine never needs to intern source spellings itself.
 */
static SC_Status sc_pp_hand_out(SC_PpState *pp, SC_Token *tok)
{
    bool latch = pp->func_macro_latch;

    if (tok->kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        uint32_t id = 0u;
        SC_String spelling = sc_pp_spell_of(pp, tok);
        /* A NULL view for an identifier can only be the desplice
         * failure signal (review board W3C3-R3 F5): identifiers
         * always have at least one byte, and the interner would
         * otherwise accept the empty spelling and mint a bogus id
         * for a token whose bytes were never resolved. Fail loudly
         * with the latched resource status instead. */
        if (spelling.data == NULL) {
            pp->fatal = SC_OUT_OF_MEMORY;
            return SC_OUT_OF_MEMORY;
        }
        SC_Status status = sc_interner_intern(pp->interner, spelling, &id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        tok->value = id;
        {
            const SC_MacroRecord *macro = sc_macro_lookup(pp->table, id);
            pp->func_macro_latch = macro != NULL && macro->function_like;
        }
        return SC_OK;
    }

    pp->func_macro_latch = false;
    if (tok->kind == (uint16_t)SC_TOKEN_LPAREN) {
        if (latch) {
            pp->arg_collecting = true;
            pp->arg_paren_depth = 1u;
        } else if (pp->arg_collecting) {
            pp->arg_paren_depth++;
        }
    } else if (tok->kind == (uint16_t)SC_TOKEN_RPAREN) {
        if (pp->arg_collecting) {
            if (pp->arg_paren_depth <= 1u) {
                pp->arg_paren_depth = 0u;
                pp->arg_collecting = false;
            } else {
                pp->arg_paren_depth--;
            }
        }
    }
    return SC_OK;
}

static void sc_pp_reset_arg_mirror(SC_PpState *pp)
{
    pp->func_macro_latch = false;
    pp->arg_collecting = false;
    pp->arg_paren_depth = 0u;
}

/* ---- engine callbacks ------------------------------------------------------ */

/*
 * The #define body stream: serves the one token pushback, then the
 * active lexer, and remembers the last token delivered so a FAILED
 * define (whose engine does not hand the terminator back on its
 * error paths) can still recover the line boundary (see
 * sc_pp_handle_define).
 */
static SC_Status sc_pp_lexer_source(void *user, SC_Token *out)
{
    SC_PpState *pp = (SC_PpState *)user;
    SC_Status status;

    if (pp->define_pushback_valid) {
        pp->define_pushback_valid = false;
        *out = pp->define_pushback;
        if (out->kind == (uint16_t)SC_TOKEN_ERROR) {
            /* Same rule as the fresh-pull branch below: a pushed-back
             * erroneous token is a diagnosed lexical error (the wave
             * 4 rawbytes finding reached this branch through the
             * function-like lookahead pushback), never a resource
             * condition. define_last records the REAL token so the
             * handle_define recovery consumes the line instead of
             * mistaking a stale token for the terminator and
             * swallowing the rest of the file. */
            pp->error_count++;
            pp->define_last = *out;
            sc_pp_diag_token(pp, out,
                             "replacement list contains an erroneous"
                             " token");
            return SC_ERROR;
        }
        pp->define_last = *out;
        return SC_OK;
    }
    status = sc_lexer_next(pp->lexer, out);
    if (status != SC_OK) {
        return status;
    }
    if (out->kind == (uint16_t)SC_TOKEN_ERROR) {
        /*
         * An erroneous token in a directive body (found by the wave 4
         * rawbytes campaign: an unterminated character constant in a
         * #define replacement list) is a DIAGNOSED lexical error,
         * not a resource condition: the define is rejected here with
         * its own diagnostic and the line is consumed by the caller's
         * SC_ERROR recovery. Letting the token reach the engine's
         * spelling copy latched the sticky resource fatal and the -E
         * drain misclassified a compile error as exit 3. define_last
         * records the real token for that recovery.
         */
        pp->error_count++;
        pp->define_last = *out;
        sc_pp_diag_token(pp, out,
                         "replacement list contains an erroneous"
                         " token");
        return SC_ERROR;
    }
    pp->define_last = *out;
    return SC_OK;
}

/*
 * The #if line token source: serves the buffered logical line and
 * then repeats EOF forever (macro.h stream contract). The buffer
 * lives in pp->scratch for the duration of the evaluation only.
 */
static SC_Status sc_pp_line_source(void *user, SC_Token *out)
{
    SC_PpState *pp = (SC_PpState *)user;

    if (pp->line_cursor < pp->line_count) {
        *out = pp->line_tokens[pp->line_cursor];
        pp->line_cursor++;
        return SC_OK;
    }
    *out = sc_pp_eof_token(pp);
    return SC_OK;
}

/*
 * pp_expr token source for the dance: pulls fully expanded tokens
 * from the temporary expander. An expansion SC_ERROR was already
 * diagnosed by the engine; an SC_TOKEN_ERROR is delivered instead so
 * the evaluator reports the expression invalid. A resource failure is
 * recorded in pp->fatal and the sentinel EOF is delivered from then
 * on, which guarantees the evaluator terminates; sc_pp_next
 * propagates the recorded status afterwards, so the discarded value
 * is never used.
 */
static SC_Status sc_pp_expr_expanded_source(void *user, SC_Token *out)
{
    SC_PpState *pp = (SC_PpState *)user;
    SC_Status status;

    if (pp->fatal != SC_OK) {
        *out = sc_pp_eof_token(pp);
        return SC_OK;
    }
    status = sc_macro_expand_next(pp->line_expander, out);
    if (status == SC_OK) {
        return SC_OK;
    }
    if (status == SC_ERROR) {
        out->kind = SC_TOKEN_ERROR;
        out->flags = SC_TOKEN_FLAG_NONE;
        out->value = 0u;
        out->offset = 0u;
        out->length = 0u;
        out->file_id = pp->input.file_id;
        return SC_OK;
    }
    pp->fatal = status;
    *out = sc_pp_eof_token(pp);
    return SC_OK;
}

/*
 * ## relex: mirrors tests/preprocessor/macro_test.c mem_relex. The
 * joined spelling is fed to the transient lexer DIRECTLY, with no
 * copy: the frozen SC_RelexFn contract (macro.h) guarantees the
 * spelling view and its backing bytes for the DURATION of this
 * call, and the transient lexer is created and destroyed inside
 * this call, so nothing that reads the slice can outlive the
 * guaranteed bytes. (Wave 3 memory checkpoint: the fixed 4096 byte
 * copy window this callback used to fill is gone together with its
 * length rejection; a paste of ANY length is now relexed.) The
 * ACTIVE lexer is snapshotted around the transient lexer so the
 * include state survives, exactly one token must lex, and
 * identifiers are interned with their value stored (macro.h
 * PUSH/PULL protocol). Relexed token offsets stay RELATIVE to the
 * spelling slice and are DISCARDED by the engine (review board
 * W3C3-R3 F2): sc_macro_paste stores the whole joined spelling in
 * the table spelling stream and keeps only the relexed kind, flags,
 * and (for identifiers) the interned id, so no slice-relative
 * offset ever escapes this callback.
 */
static SC_Status sc_pp_core_relex(void *user, SC_String spelling,
                                  SC_Token *out)
{
    SC_PpState *pp = (SC_PpState *)user;
    SC_LexerSnapshot snapshot;
    bool snapshotted;
    SC_Bytes input;
    SC_LexerInput lexer_input;
    SC_Lexer *transient;
    SC_Token first;
    SC_Token second;
    SC_Status status;

    out->kind = SC_TOKEN_ERROR;
    out->flags = SC_TOKEN_FLAG_NONE;
    out->value = 0u;
    out->offset = 0u;
    out->length = 0u;
    out->file_id = pp->input.file_id;

    if (spelling.length == 0u ||
        (spelling.data == NULL && spelling.length != 0u)) {
        return SC_OK; /* invalid paste signal per the SC_RelexFn contract */
    }

    snapshotted = sc_lexer_snapshot(pp->lexer, &snapshot) == SC_OK;

    input.data = spelling.data; /* borrowed join bytes (macro.h contract) */
    input.length = spelling.length;
    lexer_input.file_id = pp->input.file_id;
    lexer_input.input = &input;
    transient = sc_lexer_create(&lexer_input);
    if (transient == NULL) {
        if (snapshotted) {
            (void)sc_lexer_resume(pp->lexer, &snapshot);
        }
        pp->fatal = SC_OUT_OF_MEMORY;
        return SC_OUT_OF_MEMORY;
    }

    status = sc_lexer_next(transient, &first);
    if (status == SC_OK && first.kind != (uint16_t)SC_TOKEN_EOF) {
        status = sc_lexer_next(transient, &second);
        if (status == SC_OK && second.kind != (uint16_t)SC_TOKEN_EOF) {
            first.kind = SC_TOKEN_ERROR; /* multi token paste */
        }
    }
    sc_lexer_destroy(transient);

    if (snapshotted) {
        SC_Status resume_status = sc_lexer_resume(pp->lexer, &snapshot);
        if (status == SC_OK) {
            status = resume_status;
        }
    }
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (first.kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        SC_String view;
        uint32_t id = 0u;
        view.data = spelling.data + first.offset;
        view.length = first.length;
        status = sc_interner_intern(pp->interner, view, &id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        first.value = id;
    }
    *out = first;
    return SC_OK;
}

/* ---- the #if expression machinery ------------------------------------------ */

/*
 * Recreates the main expander from the stored creation arguments
 * (the callbacks are static; only the table handle is state). Used
 * once by the start sequence and after every #if dance.
 */
static SC_Status sc_pp_recreate_main_expander(SC_PpState *pp)
{
    SC_MacroExpander *ex = sc_macro_expand_create(
        pp->table, sc_pp_core_source, pp, sc_pp_core_spell, pp,
        sc_pp_core_relex, pp);
    if (ex == NULL) {
        pp->fatal = SC_OUT_OF_MEMORY;
        return SC_OUT_OF_MEMORY;
    }
    pp->expander = ex;
    return SC_OK;
}

/*
 * Evaluates the buffered controlling-expression line. When no
 * identifier of the line is a macro, the evaluator pulls the raw
 * buffered tokens directly. Otherwise the dance runs: destroy the
 * main expander (licensed by the quiescence invariant, banner),
 * evaluate through a temporary expander over the buffer, destroy it,
 * recreate the main expander from the stored creation arguments,
 * and rewind the line scratch. Every path restores the main expander
 * before it returns, so the engine is never left dead.
 */
static SC_Status sc_pp_evaluate_line(SC_PpState *pp, bool any_macro,
                                     SC_PpValue *value_out)
{
    SC_PpExpr *expr;

    if (!any_macro) {
        expr = sc_pp_expr_create(sc_pp_line_source, pp, sc_pp_line_spell, pp);
        if (expr == NULL) {
            pp->fatal = SC_OUT_OF_MEMORY;
            return SC_OUT_OF_MEMORY;
        }
        *value_out = sc_pp_expr_evaluate(expr);
        sc_pp_expr_destroy(expr);
        return pp->fatal;
    }

    /* The dance (banner). */
    sc_macro_expand_destroy(NULL);
    pp->line_expander = sc_macro_expand_create(
        pp->table, sc_pp_line_source, pp, sc_pp_line_spell, pp,
        sc_pp_core_relex, pp);
    if (pp->line_expander != NULL) {
        expr = sc_pp_expr_create(sc_pp_expr_expanded_source, pp,
                                 sc_pp_line_spell, pp);
        if (expr != NULL) {
            *value_out = sc_pp_expr_evaluate(expr);
            sc_pp_expr_destroy(expr);
        } else {
            pp->fatal = SC_OUT_OF_MEMORY;
        }
    } else {
        pp->fatal = SC_OUT_OF_MEMORY;
    }

    sc_macro_expand_destroy(NULL);
    pp->line_expander = NULL;
    {
        SC_Status recreate = sc_pp_recreate_main_expander(pp);
        if (recreate != SC_OK) {
            return recreate;
        }
    }
    pp->line_tokens = NULL;
    pp->line_count = 0u;
    pp->line_cursor = 0u;
    sc_arena_reset(&pp->scratch); /* releases the buffered line */
    return pp->fatal;
}

/*
 * Buffers one #if/#elif logical line into pp->scratch and runs the
 * `defined` prescan (C23 6.10.1p1 handled before macro replacement):
 * each `defined X` / `defined ( X )` form is replaced IN PLACE by one
 * synthesized pp-number "1"/"0" over the SC_PP_LINE_FILE_ID buffer
 * (read/write cursor compaction, ACS 56.2). In the same pass every
 * remaining identifier is interned (value stored, rule 9) and the
 * presence of any macro name is recorded, which selects direct
 * evaluation versus the expansion dance. The operand of `defined` is
 * excluded from the macro presence test (it is never replaced). A
 * `defined` not followed by a valid form is left in place for the
 * evaluator to diagnose. Loop invariants: r <= count and w <= r
 * throughout, so the compaction terminates in exactly count
 * iterations.
 */
static SC_Status sc_pp_prescan_if_line(SC_PpState *pp, SC_Token **buffer_out,
                                       size_t *count_out, SC_Token *term_out,
                                       bool *any_macro_out)
{
    SC_Token *buf = NULL;
    size_t count = 0u;
    size_t capacity = 0u;
    size_t read;
    size_t write;
    bool any_macro = false;
    SC_Token term;
    SC_Status status;
    static const SC_String defined_name = { "defined", 7u };

    for (;;) {
        SC_Token tok;
        status = sc_lexer_next(pp->lexer, &tok);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        if (sc_pp_token_is_line_end(&tok)) {
            term = tok;
            break;
        }
        if (count == capacity) {
            status = sc_pp_grow_array(&pp->scratch, sizeof(SC_Token),
                                      _Alignof(SC_Token), count, &capacity,
                                      (void **)&buf);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
        }
        buf[count] = tok;
        count++;
    }

    read = 0u;
    write = 0u;
    while (read < count) {
        SC_Token tok = buf[read];
        bool consumed_form = false;

        if (tok.kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
            SC_String spelling = sc_pp_spell_of(pp, &tok);
            if (sc_str_equal(spelling, defined_name)) {
                /* `defined X` or `defined ( X )`; anything else is
                 * left in place for the evaluator to diagnose. */
                if (read + 1u < count &&
                    buf[read + 1u].kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
                    tok = buf[read + 1u];
                    read += 2u;
                    consumed_form = true;
                } else if (read + 3u < count &&
                           buf[read + 1u].kind ==
                               (uint16_t)SC_TOKEN_LPAREN &&
                           buf[read + 2u].kind ==
                               (uint16_t)SC_TOKEN_IDENTIFIER &&
                           buf[read + 3u].kind ==
                               (uint16_t)SC_TOKEN_RPAREN) {
                    tok = buf[read + 2u];
                    read += 4u;
                    consumed_form = true;
                }
                if (consumed_form) {
                    uint32_t id = 0u;
                    SC_String operand = sc_pp_spell_of(pp, &tok);
                    SC_Status intern_status =
                        sc_interner_intern(pp->interner, operand, &id);
                    if (intern_status != SC_OK) {
                        pp->fatal = intern_status;
                        return intern_status;
                    }
                    buf[write].kind = SC_TOKEN_PP_NUMBER;
                    buf[write].flags = SC_TOKEN_FLAG_NONE;
                    buf[write].value = 0u;
                    buf[write].file_id = SC_PP_LINE_FILE_ID;
                    buf[write].length = 1u;
                    buf[write].offset =
                        sc_macro_lookup(pp->table, id) != NULL ? 0u : 1u;
                    write++;
                    continue;
                }
            }
            /* Remaining identifier: intern (rule 9) and test for
             * macro presence to decide whether the dance is needed.
             * A NULL spelling view is the desplice failure signal
             * (W3C3-R3 F5, mirrored from sc_pp_hand_out): fail with
             * the latched resource status instead of interning the
             * empty spelling. */
            if (spelling.data == NULL) {
                pp->fatal = SC_OUT_OF_MEMORY;
                return SC_OUT_OF_MEMORY;
            }
            {
                uint32_t id = 0u;
                SC_Status intern_status =
                    sc_interner_intern(pp->interner, spelling, &id);
                if (intern_status != SC_OK) {
                    pp->fatal = intern_status;
                    return intern_status;
                }
                tok.value = id;
                if (sc_macro_lookup(pp->table, id) != NULL) {
                    any_macro = true;
                }
            }
        }
        buf[write] = tok;
        write++;
        read++;
    }

    *buffer_out = buf;
    *count_out = write;
    *term_out = term;
    *any_macro_out = any_macro;
    return SC_OK;
}

/*
 * Full #if/#elif evaluation: prescan, evaluate (direct or dance),
 * map the result to the group decision. is_valid false counts as one
 * observed error (the evaluator already emitted its diagnostic) and
 * takes the group as false.
 */
/*
 * #line operand preparation (C23 6.10.1: the #line pp-tokens are
 * macro expanded before interpretation). Buffers the logical line
 * after the directive name (identifiers interned; any_macro flags
 * whether an operand references a macro). Without macros the raw
 * buffered tokens are the interpretation input; with macros the
 * dance (same protocol as #if, licensed by the quiescence
 * invariant) runs a temporary expander over the buffer and collects
 * the expanded tokens into a scratch array. The main expander is
 * restored before every return; the caller owns resetting
 * pp->scratch after interpretation. *tokens_out stays valid until
 * that reset.
 */
static SC_Status sc_pp_expand_line_tokens(SC_PpState *pp, const SC_Token *name,
                                          SC_Token **tokens_out,
                                          size_t *count_out, SC_Token *term_out)
{
    SC_Token *buf = NULL;
    size_t count = 0u;
    size_t capacity = 0u;
    bool any_macro = false;
    SC_Token term;
    SC_Status status;

    (void)name;

    for (;;) {
        SC_Token tok;
        status = sc_lexer_next(pp->lexer, &tok);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        if (sc_pp_token_is_line_end(&tok)) {
            term = tok;
            break;
        }
        if (count == capacity) {
            status = sc_pp_grow_array(&pp->scratch, sizeof(SC_Token),
                                      _Alignof(SC_Token), count, &capacity,
                                      (void **)&buf);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
        }
        if (tok.kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
            uint32_t id = 0u;
            SC_String spelling = sc_pp_spell_of(pp, &tok);
            status = sc_interner_intern(pp->interner, spelling, &id);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
            tok.value = id;
            if (sc_macro_lookup(pp->table, id) != NULL) {
                any_macro = true;
            }
        }
        buf[count] = tok;
        count++;
    }

    if (!any_macro) {
        *tokens_out = buf;
        *count_out = count;
        *term_out = term;
        return SC_OK;
    }

    /* The dance: same steps and restore protocol as sc_pp_evaluate_line. */
    pp->line_tokens = buf;
    pp->line_count = count;
    pp->line_cursor = 0u;
    sc_macro_expand_destroy(NULL);
    pp->line_expander = sc_macro_expand_create(
        pp->table, sc_pp_line_source, pp, sc_pp_line_spell, pp,
        sc_pp_core_relex, pp);
    if (pp->line_expander != NULL) {
        SC_Token *expanded = NULL;
        size_t exp_count = 0u;
        size_t exp_capacity = 0u;
        for (;;) {
            SC_Token tok;
            status = sc_macro_expand_next(pp->line_expander, &tok);
            if (status == SC_ERROR) {
                /* Expansion error: already diagnosed; the partial
                 * prefix is what the interpreter will reject. */
                pp->error_count++;
                break;
            }
            if (status != SC_OK) {
                pp->fatal = status;
                break;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_EOF) {
                break;
            }
            if (exp_count == exp_capacity) {
                status = sc_pp_grow_array(&pp->scratch, sizeof(SC_Token),
                                          _Alignof(SC_Token), exp_count,
                                          &exp_capacity, (void **)&expanded);
                if (status != SC_OK) {
                    pp->fatal = status;
                    break;
                }
            }
            expanded[exp_count] = tok;
            exp_count++;
        }
        if (pp->fatal == SC_OK) {
            *tokens_out = expanded;
            *count_out = exp_count;
            *term_out = term;
        }
    } else {
        pp->fatal = SC_OUT_OF_MEMORY;
    }

    sc_macro_expand_destroy(NULL);
    pp->line_expander = NULL;
    {
        SC_Status recreate = sc_pp_recreate_main_expander(pp);
        if (recreate != SC_OK) {
            return recreate;
        }
    }
    pp->line_tokens = NULL;
    pp->line_count = 0u;
    pp->line_cursor = 0u;
    return pp->fatal;
}

static SC_Status sc_pp_evaluate_group(SC_PpState *pp, const SC_Token *name,
                                      bool *decision_out, SC_Token *term_out)
{
    SC_Token *buffer;
    size_t count;
    SC_Token term;
    bool any_macro;
    SC_PpValue value;
    SC_Status status;

    value.value = 0u;
    value.is_signed = false;
    value.is_valid = false;

    status = sc_pp_prescan_if_line(pp, &buffer, &count, &term, &any_macro);
    if (status != SC_OK) {
        return status;
    }
    pp->line_tokens = buffer;
    pp->line_count = count;
    pp->line_cursor = 0u;

    status = sc_pp_evaluate_line(pp, any_macro, &value);
    if (status != SC_OK) {
        /* Resource failure: fatal is recorded; the caller propagates
         * and the outer pipeline stops pulling. */
        return status;
    }

    pp->line_tokens = NULL;
    pp->line_count = 0u;
    pp->line_cursor = 0u;
    *term_out = term;

    if (!value.is_valid) {
        pp->error_count++; /* observed; the evaluator diagnosed it */
        *decision_out = false;
    } else {
        *decision_out = value.value != 0u;
    }
    (void)name;
    return SC_OK;
}

/* ---- #line bookkeeping ------------------------------------------------------ */

/*
 * Appends one #line adjustment record: delta = N - physical line of
 * the FOLLOWING line (= physical line of the '#' + 1). When the
 * manager cannot locate the '#' token (best effort), no record is
 * written and the directive has no effect.
 */
static SC_Status sc_pp_record_line(SC_PpState *pp, const SC_Token *hash,
                                   uint64_t number, SC_String filename)
{
    uint32_t physical = 0u;
    uint32_t column = 0u;
    int64_t delta;
    SC_PpLineAdj *record;
    SC_String stored;
    SC_Status status;

    if (sc_source_locate(pp->mgr, hash->file_id, hash->offset, &physical,
                         &column) != SC_OK) {
        return SC_OK; /* best effort: no adjustment point */
    }
    delta = (int64_t)number - ((int64_t)physical + 1);

    status = sc_pp_copy_string(pp, filename, &stored);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (pp->adj_count == pp->adj_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_PpLineAdj),
                                  _Alignof(SC_PpLineAdj), pp->adj_count,
                                  &pp->adj_capacity, (void **)&pp->adjs);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    record = &pp->adjs[pp->adj_count];
    record->file_id = hash->file_id;
    record->hash_offset = hash->offset;
    record->delta = delta;
    record->filename = stored;
    pp->adj_count++;
    return SC_OK;
}

/* ---- directive handlers ---------------------------------------------------- */

/* #define; consumes the whole line and reports its terminator. */
static SC_Status sc_pp_handle_define(SC_PpState *pp, const SC_Token *name,
                                     SC_Token *term)
{
    SC_Token macro_name;
    SC_Token next;
    SC_Token terminator;
    SC_Token tok;
    SC_String name_spelling;
    uint32_t *params = NULL;
    size_t param_count = 0u;
    size_t param_capacity = 0u;
    bool function_like;
    bool need_param = true;
    SC_Status status;

    status = sc_lexer_next(pp->lexer, &macro_name);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (sc_pp_token_is_line_end(&macro_name)) {
        sc_pp_diag_token(pp, name, "'#define' requires a macro name");
        *term = macro_name;
        return SC_OK;
    }
    if (macro_name.kind != (uint16_t)SC_TOKEN_IDENTIFIER) {
        sc_pp_diag_token(pp, &macro_name,
                         "macro names must be identifiers");
        return sc_pp_consume_line(pp, term);
    }

    status = sc_lexer_next(pp->lexer, &next);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    function_like = next.kind == (uint16_t)SC_TOKEN_LPAREN &&
                    !sc_pp_token_is_line_end(&next) &&
                    sc_pp_tokens_adjacent(pp, &macro_name, &next);
    if (!function_like) {
        pp->define_pushback = next;
        pp->define_pushback_valid = true;
    } else {
        /* Collect the parameter list: '(' IDENT (',' IDENT)* ')'. */
        for (;;) {
            status = sc_lexer_next(pp->lexer, &tok);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
            if (sc_pp_token_is_line_end(&tok)) {
                sc_pp_diag_token(pp, name,
                                 "unterminated macro parameter list");
                *term = tok;
                return SC_OK;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_RPAREN && !need_param) {
                break; /* ')' ends the list */
            }
            if (need_param) {
                if (tok.kind == (uint16_t)SC_TOKEN_ELLIPSIS) {
                    sc_pp_diag_token(pp, &tok,
                                     "variadic macros are not supported");
                    return sc_pp_consume_line(pp, term);
                }
                if (tok.kind != (uint16_t)SC_TOKEN_IDENTIFIER) {
                    sc_pp_diag_token(pp, &tok,
                                     "expected a macro parameter name");
                    return sc_pp_consume_line(pp, term);
                }
                {
                    uint32_t id = 0u;
                    size_t i;
                    SC_String spelling = sc_pp_spell_of(pp, &tok);
                    /* NULL view = desplice failure signal
                     * (W3C3-R3 F5, mirrored from sc_pp_hand_out):
                     * never intern the empty spelling for an
                     * identifier parameter name. */
                    if (spelling.data == NULL) {
                        pp->fatal = SC_OUT_OF_MEMORY;
                        return SC_OUT_OF_MEMORY;
                    }
                    status = sc_interner_intern(pp->interner, spelling, &id);
                    if (status != SC_OK) {
                        pp->fatal = status;
                        return status;
                    }
                    for (i = 0u; i < param_count; ++i) {
                        if (params[i] == id) {
                            sc_pp_diag_token(pp, &tok,
                                             "duplicate macro parameter"
                                             " name");
                            return sc_pp_consume_line(pp, term);
                        }
                    }
                    if (param_count == param_capacity) {
                        status = sc_pp_grow_array(
                            &pp->scratch, sizeof(uint32_t), _Alignof(uint32_t),
                            param_count, &param_capacity, (void **)&params);
                        if (status != SC_OK) {
                            pp->fatal = status;
                            return status;
                        }
                    }
                    params[param_count] = id;
                    param_count++;
                }
                need_param = false;
                continue;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_COMMA) {
                need_param = true;
                continue;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_ELLIPSIS) {
                sc_pp_diag_token(pp, &tok,
                                 "variadic macros are not supported");
                return sc_pp_consume_line(pp, term);
            }
            sc_pp_diag_token(pp, &tok,
                             "expected ',' or ')' after a parameter");
            return sc_pp_consume_line(pp, term);
        }
    }

    /* The engine consumes the replacement list to the line end and
     * hands the terminator back through *terminator on success. */
    name_spelling = sc_pp_spell_of(pp, &macro_name);
    status = sc_macro_define_from_stream(
        pp->table, name_spelling, function_like, params,
        (uint32_t)param_count, sc_pp_lexer_source, pp, sc_pp_core_spell, pp,
        &terminator);
    pp->define_pushback_valid = false;

    if (status == SC_OK) {
        *term = terminator;
        return SC_OK;
    }
    if (status == SC_ERROR) {
        /* The engine already diagnosed; observe the error and
         * recover the line boundary it did not hand back: the last
         * token the stream delivered is the terminator when it is a
         * line end, otherwise the line is consumed to resync. */
        pp->error_count++;
        if (sc_pp_token_is_line_end(&pp->define_last)) {
            *term = pp->define_last;
            return SC_OK;
        }
        return sc_pp_consume_line(pp, term);
    }
    pp->fatal = status;
    return status;
}

/* #undef; a name that is not a macro is a silent no-op (C23). */
static SC_Status sc_pp_handle_undef(SC_PpState *pp, const SC_Token *name,
                                    SC_Token *term)
{
    SC_Token macro_name;
    SC_Status status;

    status = sc_lexer_next(pp->lexer, &macro_name);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (sc_pp_token_is_line_end(&macro_name)) {
        sc_pp_diag_token(pp, name, "'#undef' requires a macro name");
        *term = macro_name;
        return SC_OK;
    }
    if (macro_name.kind != (uint16_t)SC_TOKEN_IDENTIFIER) {
        sc_pp_diag_token(pp, &macro_name,
                         "macro names must be identifiers");
        return sc_pp_consume_line(pp, term);
    }
    {
        uint32_t id = 0u;
        SC_String spelling = sc_pp_spell_of(pp, &macro_name);
        status = sc_interner_intern(pp->interner, spelling, &id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        status = sc_macro_undef(pp->table, id);
        if (status != SC_OK && status != SC_ERROR) {
            pp->fatal = status;
            return status;
        }
        /* SC_ERROR: not a macro; C23 makes this a no-op. */
    }
    return sc_pp_reject_extra_tokens(pp, "'#undef'", term);
}

/* #error: joins the raw spellings of the line, single spaced. */
static SC_Status sc_pp_handle_error(SC_PpState *pp, const SC_Token *name,
                                    SC_Token *term)
{
    char message[SC_PP_ERROR_MSG_MAX];
    size_t used = 0u;
    SC_Token tok;
    SC_Status status;

    for (;;) {
        status = sc_lexer_next(pp->lexer, &tok);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        if (sc_pp_token_is_line_end(&tok)) {
            break;
        }
        {
            SC_String spelling = sc_pp_spell_of(pp, &tok);
            if (used != 0u) {
                used = sc_pp_append_bytes(message, sizeof(message), used,
                                          " ", 1u);
            }
            used = sc_pp_append_bytes(message, sizeof(message), used,
                                       spelling.data, spelling.length);
        }
    }

    {
        SC_String text;
        text.data = message;
        text.length = used;
        sc_pp_diag_message_token(pp, name, text);
    }
    *term = tok;
    return SC_OK;
}

/*
 * #line: '#line pp-number string-literal(opt)'. The digit sequence
 * is parsed as a bounded decimal (C23 requires 1..2147483647; ten
 * digits cannot overflow uint64). Extra tokens after the filename
 * are diagnosed.
 */
static SC_Status sc_pp_handle_line(SC_PpState *pp, const SC_Token *hash,
                                   const SC_Token *name, SC_Token *term)
{
    SC_Token *tokens = NULL;
    size_t count = 0u;
    SC_Status status;
    uint64_t value = 0u;
    size_t i;
    bool valid_digits;
    SC_String filename = sc_pp_empty_view();

    /*
     * C23 6.10.1: the #line operands are macro expanded before
     * interpretation. The buffered (possibly expanded) tokens are
     * interpreted as: digit-sequence [string-literal]; extra tokens
     * are diagnosed and the line is otherwise consumed.
     */
    status = sc_pp_expand_line_tokens(pp, name, &tokens, &count, term);
    if (status != SC_OK) {
        return status;
    }

    if (count == 0u) {
        sc_pp_diag_token(pp, name, "'#line' requires a digit sequence");
        goto done;
    }
    if (tokens[0].kind != (uint16_t)SC_TOKEN_PP_NUMBER) {
        sc_pp_diag_token(pp, &tokens[0], "'#line' requires a digit sequence");
        goto done;
    }
    {
        SC_String spelling = sc_pp_spell_of(pp, &tokens[0]);
        valid_digits = spelling.length != 0u && spelling.length <= 10u &&
                       spelling.data != NULL;
        for (i = 0u; valid_digits && i < spelling.length; ++i) {
            char c = spelling.data[i];
            if (c < '0' || c > '9') {
                valid_digits = false;
                break;
            }
            value = value * 10u + (uint64_t)(c - '0');
        }
    }
    if (!valid_digits || value < 1u || value > (uint64_t)SC_PP_LINE_MAX) {
        sc_pp_diag_token(pp, &tokens[0], "invalid '#line' digit sequence");
        goto done;
    }
    if (count >= 2u) {
        if (tokens[1].kind != (uint16_t)SC_TOKEN_STRING_CONST) {
            sc_pp_diag_token(pp, &tokens[1],
                             "'#line' file name must be a string literal");
            goto done;
        }
        {
            SC_String spelling = sc_pp_spell_of(pp, &tokens[1]);
            if (spelling.length >= 2u && spelling.data != NULL) {
                filename.data = spelling.data + 1u;
                filename.length = spelling.length - 2u;
            }
        }
        if (count >= 3u) {
            sc_pp_diag_token(pp, &tokens[2], "extra tokens after '#line'");
            goto done;
        }
    }

    status = sc_pp_record_line(pp, hash, value, filename);
    if (status != SC_OK) {
        sc_arena_reset(&pp->scratch); /* releases the line buffers */
        return status;
    }

done:
    sc_arena_reset(&pp->scratch); /* releases the line buffers */
    return SC_OK;
}

static SC_Status sc_pp_handle_pragma(SC_PpState *pp, const SC_Token *name,
                                     SC_Token *term)
{
    SC_Token tok;
    SC_Status status;
    bool is_once = false;
    static const SC_String once_name = { "once", 4u };

    status = sc_lexer_next(pp->lexer, &tok);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (!sc_pp_token_is_line_end(&tok) &&
        tok.kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        SC_String spelling = sc_pp_spell_of(pp, &tok);
        is_once = sc_str_equal(spelling, once_name);
    }
    if (!is_once) {
        sc_pp_diag_token(pp, name,
                         "#pragma is not supported except '#pragma once'");
        if (sc_pp_token_is_line_end(&tok)) {
            *term = tok;
            return SC_OK;
        }
        return sc_pp_consume_line(pp, term);
    }

    /* Mark the CURRENT file's resolved path (banner limitation). */
    {
        SC_String path = pp->include_count != 0u
                             ? pp->includes[pp->include_count - 1u].path
                             : pp->input.path;
        status = sc_pp_once_add(pp, path);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    if (sc_pp_token_is_line_end(&tok)) {
        *term = tok;
        return SC_OK;
    }
    return sc_pp_consume_line(pp, term);
}

/* ---- include resolution ------------------------------------------------------ */

/*
 * #include: parses the header name (quoted string form, or angle
 * form joining the raw spellings up to the first '>'), then resolves
 * and opens it. The trailing tokens of the directive line are NOT
 * consumed from the includer: the lexer is snapshotted right after
 * the header name, the include file is lexed to its EOF, and the
 * includer's line tail is pulled (and diagnosed when non-empty) after
 * the include is resumed (sc_pp_core_source). *opened is true only
 * when the include file became the active lexer; every other path
 * has consumed the directive line and reports *term.
 */
static SC_Status sc_pp_handle_include(SC_PpState *pp, const SC_Token *name,
                                      bool *opened, SC_Token *term)
{
    SC_Token first;
    SC_Token tok;
    bool quoted = false;
    SC_String header = sc_pp_empty_view();
    char *name_buffer = NULL; /* angle form join (scratch) */
    char *cand_buffer = NULL; /* candidate paths and built messages */
    SC_Status status;
    size_t i;
    size_t attempts;

    *opened = false;
    *term = sc_pp_eof_token(pp);

    status = sc_lexer_next(pp->lexer, &first);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (sc_pp_token_is_line_end(&first)) {
        sc_pp_diag_token(pp, name, "'#include' requires a header name");
        *term = first;
        return SC_OK;
    }

    if (first.kind == (uint16_t)SC_TOKEN_STRING_CONST) {
        SC_String spelling = sc_pp_spell_of(pp, &first);
        quoted = true;
        if (spelling.length < 2u || spelling.data == NULL) {
            sc_pp_diag_token(pp, &first,
                             "'#include' has an invalid header name");
            return sc_pp_consume_line(pp, term);
        }
        header.data = spelling.data + 1u;
        header.length = spelling.length - 2u;
    } else if (first.kind == (uint16_t)SC_TOKEN_LT) {
        quoted = false;
        name_buffer = (char *)sc_arena_alloc(&pp->scratch,
                                             (size_t)SC_PP_MAX_PATH, 1u);
        if (name_buffer == NULL) {
            pp->fatal = SC_OUT_OF_MEMORY;
            return SC_OUT_OF_MEMORY;
        }
        header.data = name_buffer;
        header.length = 0u;
        for (;;) {
            SC_String spelling;
            status = sc_lexer_next(pp->lexer, &tok);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
            if (sc_pp_token_is_line_end(&tok)) {
                sc_pp_diag_token(pp, name,
                                 "'#include' header name is unterminated");
                *term = tok;
                return SC_OK;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_GT) {
                break; /* '>' ends the header name */
            }
            spelling = sc_pp_spell_of(pp, &tok);
            if (header.length + spelling.length > (size_t)SC_PP_MAX_PATH) {
                sc_pp_diag_token(pp, &tok,
                                 "include header name exceeds the path"
                                 " bound");
                return sc_pp_consume_line(pp, term);
            }
            if (spelling.length != 0u) {
                sc_memcpy(name_buffer + header.length, spelling.data,
                          spelling.length);
            }
            header.length += spelling.length;
        }
    } else {
        sc_pp_diag_token(pp, &first,
                         "macro-generated include header names are"
                         " not supported");
        return sc_pp_consume_line(pp, term);
    }

    if (header.length == 0u || header.data == NULL) {
        sc_pp_diag_token(pp, &first, "'#include' has an empty header name");
        return sc_pp_consume_line(pp, term);
    }

    if (pp->include_count >= (size_t)SC_PP_MAX_INCLUDE_DEPTH) {
        sc_pp_diag_token(pp, name, "include nesting too deep");
        return sc_pp_consume_line(pp, term);
    }
    if (!sc_checked_add(pp->include_path_count,
                        quoted ? 1u : 0u, &attempts)) {
        pp->fatal = SC_OVERFLOW;
        return SC_OVERFLOW;
    }

    cand_buffer = (char *)sc_arena_alloc(&pp->scratch, (size_t)SC_PP_MAX_PATH,
                                         1u);
    if (cand_buffer == NULL) {
        pp->fatal = SC_OUT_OF_MEMORY;
        return SC_OUT_OF_MEMORY;
    }

    {
        bool resolved = false;
        bool once_seen = false;
        uint32_t file_id = 0u;
        SC_Bytes mapping;
        SC_String resolved_path = sc_pp_empty_view();
        size_t used;

        /* Search (frozen contract): each -I path in command line
         * order, then the directory of the including file for quoted
         * forms only. Bounded by attempts iterations. */
        for (i = 0u; i < attempts; ++i) {
            SC_String dir;
            bool join_slash;
            size_t total;
            SC_String candidate;
            uint32_t id = 0u;

            if (i < pp->include_path_count) {
                dir = pp->include_paths[i];
            } else {
                /* Directory of the including file: the main file's
                 * path or the active include's resolved path, up to
                 * and including its last '/'; "." when it has none. */
                SC_String path = pp->include_count != 0u
                                     ? pp->includes[pp->include_count - 1u]
                                           .path
                                     : pp->input.path;
                size_t last = path.length;
                while (last != 0u && path.data[last - 1u] != '/') {
                    last--;
                }
                if (last != 0u) {
                    dir.data = path.data;
                    dir.length = last;
                } else {
                    dir.data = ".";
                    dir.length = 1u;
                }
            }

            join_slash = dir.length != 0u && dir.data[dir.length - 1u] != '/';
            if (!sc_checked_add(dir.length, header.length, &total) ||
                (join_slash && !sc_checked_add(total, 1u, &total)) ||
                total > (size_t)SC_PP_MAX_PATH) {
                /* Unrepresentable for the manager (banner): the
                 * candidate cannot exist. */
                continue;
            }
            if (dir.length != 0u) {
                sc_memcpy(cand_buffer, dir.data, dir.length);
            }
            if (join_slash) {
                cand_buffer[dir.length] = '/';
            }
            sc_memcpy(cand_buffer + dir.length + (join_slash ? 1u : 0u),
                      header.data, header.length);
            candidate.data = cand_buffer;
            candidate.length = total;

            if (sc_pp_once_seen(pp, candidate)) {
                /* Pragma once file: skipped entirely, not even opened
                 * (frozen contract); the directive line is consumed. */
                once_seen = true;
                resolved = true;
                break;
            }

            status = sc_source_register(pp->mgr, candidate, &id);
            if (status == SC_IO_ERROR || status == SC_INVALID_ARGUMENT) {
                continue; /* candidate does not exist */
            }
            if (status != SC_OK) {
                /* Resource failure: the manager's file records are
                 * arena grown, so exhaustion is a hard failure and
                 * every further register fails alike; stop the
                 * search loudly. */
                sc_pp_diag_token(pp, name,
                                 "the translation unit has too many files");
                return sc_pp_consume_line(pp, term);
            }
            status = sc_source_map(pp->mgr, id, &mapping);
            if (status != SC_OK) {
                sc_pp_diag_token(pp, name, "cannot open include file");
                return sc_pp_consume_line(pp, term);
            }
            file_id = id;
            resolved = true;
            resolved_path = candidate;
            break;
        }

        if (!resolved) {
            used = sc_pp_append_bytes(cand_buffer, (size_t)SC_PP_MAX_PATH, 0u,
                                      "cannot open include file: ",
                                      sc_pp_cstr_len("cannot open include"
                                                     " file: "));
            used = sc_pp_append_bytes(cand_buffer, (size_t)SC_PP_MAX_PATH,
                                      used, header.data, header.length);
            {
                SC_String text;
                text.data = cand_buffer;
                text.length = used;
                sc_pp_diag_message_token(pp, name, text);
            }
            return sc_pp_consume_line(pp, term);
        }
        if (once_seen) {
            return sc_pp_consume_line(pp, term);
        }

        /* Open: snapshot the includer AFTER the header name, copy the
         * resolved path into long lived storage, record the file and
         * mapping, then switch the active lexer. */
        {
            SC_LexerSnapshot snapshot;
            SC_PpInclude *record;
            SC_PpFile *file_entry;
            SC_LexerInput lexer_input;
            SC_Lexer *lexer;

            if (sc_lexer_snapshot(pp->lexer, &snapshot) != SC_OK) {
                pp->fatal = SC_OUT_OF_MEMORY;
                return SC_OUT_OF_MEMORY;
            }
            status = sc_pp_copy_string(pp, resolved_path, &resolved_path);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
            if (mapping.data == NULL) {
                /* Empty file: the manager maps empty files as
                 * {NULL, 0}; substitute the static one byte view so
                 * the lexer accepts it (banner). */
                mapping.data = sc_pp_empty_file_bytes;
            }

            if (pp->file_count == pp->file_capacity) {
                status = sc_pp_grow_array(
                    &pp->arena, sizeof(SC_PpFile), _Alignof(SC_PpFile),
                    pp->file_count, &pp->file_capacity, (void **)&pp->files);
                if (status != SC_OK) {
                    pp->fatal = status;
                    return status;
                }
            }
            file_entry = &pp->files[pp->file_count];
            file_entry->file_id = file_id;
            file_entry->bytes = mapping;
            pp->file_count++;

            if (pp->include_count == pp->include_capacity) {
                status = sc_pp_grow_array(
                    &pp->arena, sizeof(SC_PpInclude), _Alignof(SC_PpInclude),
                    pp->include_count, &pp->include_capacity,
                    (void **)&pp->includes);
                if (status != SC_OK) {
                    pp->fatal = status;
                    return status;
                }
            }
            record = &pp->includes[pp->include_count];
            record->snapshot = snapshot;
            record->file_id = file_id;
            record->path = resolved_path;
            pp->include_count++;

            lexer_input.file_id = file_id;
            lexer_input.input = &pp->files[pp->file_count - 1u].bytes;
            lexer = sc_lexer_create(&lexer_input);
            if (lexer == NULL) {
                pp->include_count--; /* roll the unopened record back */
                pp->file_count--;
                pp->fatal = SC_OUT_OF_MEMORY;
                return SC_OUT_OF_MEMORY;
            }
            pp->lexer = lexer;
        }
    }

    *opened = true; /* the outer loop pulls from the include now */
    return SC_OK;
}

/* ---- nesting directive drivers ---------------------------------------------- */

/* #if: evaluate the controlling expression, push the group. */
static SC_Status sc_pp_do_if(SC_PpState *pp, const SC_Token *name,
                             SC_Token *term)
{
    bool parent_skip = sc_pp_skipping(pp);
    bool active = false;
    SC_Status status;

    if (parent_skip) {
        /* Skipped group: no evaluation, no diagnostics, no parsing;
         * the group is pushed as skipping (frozen contract). */
        status = sc_pp_consume_line(pp, term);
        if (status != SC_OK) {
            return status;
        }
    } else {
        status = sc_pp_evaluate_group(pp, name, &active, term);
        if (status != SC_OK) {
            return status;
        }
    }
    status = sc_pp_cond_push(pp, name, parent_skip, active);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    return SC_OK;
}

/* #ifdef / #ifndef: table lookup only (no macro expansion). */
static SC_Status sc_pp_do_ifdef(SC_PpState *pp, const SC_Token *name,
                                bool negate, SC_Token *term)
{
    SC_Token macro_name;
    SC_Status status;
    bool found = false;

    status = sc_lexer_next(pp->lexer, &macro_name);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (sc_pp_token_is_line_end(&macro_name)) {
        sc_pp_diag_token(pp, name, "expected a macro name");
        *term = macro_name;
        return SC_OK; /* malformed: no group is opened */
    }
    if (macro_name.kind != (uint16_t)SC_TOKEN_IDENTIFIER) {
        sc_pp_diag_token(pp, &macro_name, "macro names must be identifiers");
        return sc_pp_consume_line(pp, term); /* no group is opened */
    }
    {
        uint32_t id = 0u;
        SC_String spelling = sc_pp_spell_of(pp, &macro_name);
        status = sc_interner_intern(pp->interner, spelling, &id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        found = sc_macro_lookup(pp->table, id) != NULL;
    }
    /* Extra tokens after the operand are a directive syntax error. */
    status = sc_pp_reject_extra_tokens(pp, "'#ifdef'/'#ifndef'", term);
    if (status != SC_OK) {
        return status;
    }
    /*
     * C23 6.10.1: inside a skipped group only the nesting directives
     * are processed and NO condition is evaluated: the nested group
     * is pushed as skipping. The enclosing state decides, exactly
     * like sc_pp_do_if does with its parent_skip.
     */
    status = sc_pp_cond_push(pp, name, sc_pp_skipping(pp),
                             sc_pp_skipping(pp) ? false
                                                : (negate ? !found : found));
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    return SC_OK;
}

/* #elif: manage the innermost group without pushing a new one. */
static SC_Status sc_pp_do_elif(SC_PpState *pp, const SC_Token *name,
                               SC_Token *term)
{
    SC_PpCond *top;
    bool decision = false;
    SC_Status status;

    if (pp->cond_count == 0u) {
        sc_pp_diag_token(pp, name, "'#elif' without a matching '#if'");
        return sc_pp_consume_line(pp, term);
    }
    top = &pp->conds[pp->cond_count - 1u];
    if (top->seen_else) {
        sc_pp_diag_token(pp, name, "'#elif' after '#else'");
        return sc_pp_consume_line(pp, term);
    }
    if (!top->parent_skip && !top->taken) {
        /* This branch can still be taken; evaluate it. */
        status = sc_pp_evaluate_group(pp, name, &decision, term);
        if (status != SC_OK) {
            return status;
        }
        top->active = decision;
        if (decision) {
            top->taken = true;
        }
    } else {
        /* The enclosing state skips, or a branch was already taken:
         * never evaluate (frozen contract). */
        status = sc_pp_consume_line(pp, term);
        if (status != SC_OK) {
            return status;
        }
        top->active = false;
    }
    return SC_OK;
}

/*
 * #elifdef / #elifndef: elif family (they participate in group
 * nesting and branch selection like #elif), but their defined-ness
 * evaluation is unsupported in wave 2. The directive is diagnosed
 * in EVERY group state (the frozen contract forbids silently
 * accepting an unsupported form whose semantics this pp cannot
 * compute), the branch is conservatively never taken, and a later
 * #else/#endif of the group still works because the group state
 * machine advances exactly like a #elif that evaluated false.
 */
static SC_Status sc_pp_do_elif_unsupported(SC_PpState *pp,
                                            const SC_Token *name,
                                            const char *spelling,
                                            SC_Token *term)
{
    SC_PpCond *top;
    char message[32];
    size_t used = 0u;
    SC_Status status;

    if (pp->cond_count == 0u) {
        sc_pp_diag_token(pp, name, "'#elifdef' or '#elifndef' without a"
                                   " matching '#if'");
        return sc_pp_consume_line(pp, term);
    }
    top = &pp->conds[pp->cond_count - 1u];
    if (top->seen_else) {
        sc_pp_diag_token(pp, name, "'#elifdef' or '#elifndef' after"
                                   " '#else'");
        return sc_pp_consume_line(pp, term);
    }

    used = sc_pp_append_bytes(message, sizeof(message), used, "'#", 2u);
    used = sc_pp_append_bytes(message, sizeof(message), used, spelling,
                              sc_pp_cstr_len(spelling));
    used = sc_pp_append_bytes(message, sizeof(message), used,
                              "' is not supported",
                              sc_pp_cstr_len("' is not supported"));
    {
        SC_String text;
        text.data = message;
        text.length = used;
        sc_pp_diag_message_token(pp, name, text);
    }

    top->active = false; /* conservative: the branch never activates */
    status = sc_pp_consume_line(pp, term);
    return status;
}

/* #else: flip the innermost group once. */
static SC_Status sc_pp_do_else(SC_PpState *pp, const SC_Token *name,
                               SC_Token *term)
{
    SC_PpCond *top;

    if (pp->cond_count == 0u) {
        sc_pp_diag_token(pp, name, "'#else' without a matching '#if'");
        return sc_pp_consume_line(pp, term);
    }
    top = &pp->conds[pp->cond_count - 1u];
    if (top->seen_else) {
        sc_pp_diag_token(pp, name, "duplicate '#else'");
        return sc_pp_consume_line(pp, term);
    }
    top->seen_else = true;
    top->active = !top->parent_skip && !top->taken;
    return sc_pp_reject_extra_tokens(pp, "'#else'", term);
}

/* #endif: pop the innermost group. */
static SC_Status sc_pp_do_endif(SC_PpState *pp, const SC_Token *name,
                                SC_Token *term)
{
    if (pp->cond_count == 0u) {
        sc_pp_diag_token(pp, name, "'#endif' without a matching '#if'");
        return sc_pp_consume_line(pp, term);
    }
    pp->cond_count--;
    return sc_pp_reject_extra_tokens(pp, "'#endif'", term);
}

/* ---- directive dispatch ------------------------------------------------------ */

typedef enum {
    SC_PP_DIR_DEFINE = 1,
    SC_PP_DIR_UNDEF,
    SC_PP_DIR_INCLUDE,
    SC_PP_DIR_IF,
    SC_PP_DIR_IFDEF,
    SC_PP_DIR_IFNDEF,
    SC_PP_DIR_ELIF,
    SC_PP_DIR_ELIFDEF,
    SC_PP_DIR_ELIFNDEF,
    SC_PP_DIR_ELSE,
    SC_PP_DIR_ENDIF,
    SC_PP_DIR_ERROR,
    SC_PP_DIR_LINE,
    SC_PP_DIR_PRAGMA,
    SC_PP_DIR_UNSUPPORTED
} SC_PpDirectiveKind;

typedef struct {
    const char *name;
    uint8_t kind;
} SC_PpDirectiveName;

/*
 * Directive name table. "if" and "else" are C keywords at the token
 * level; the match is on spelling bytes (banner recognition rule).
 */
static const SC_PpDirectiveName sc_pp_directive_table[] = {
    { "define", (uint8_t)SC_PP_DIR_DEFINE },
    { "undef", (uint8_t)SC_PP_DIR_UNDEF },
    { "include", (uint8_t)SC_PP_DIR_INCLUDE },
    { "if", (uint8_t)SC_PP_DIR_IF },
    { "ifdef", (uint8_t)SC_PP_DIR_IFDEF },
    { "ifndef", (uint8_t)SC_PP_DIR_IFNDEF },
    { "elif", (uint8_t)SC_PP_DIR_ELIF },
    { "elifdef", (uint8_t)SC_PP_DIR_ELIFDEF },
    { "elifndef", (uint8_t)SC_PP_DIR_ELIFNDEF },
    { "else", (uint8_t)SC_PP_DIR_ELSE },
    { "endif", (uint8_t)SC_PP_DIR_ENDIF },
    { "error", (uint8_t)SC_PP_DIR_ERROR },
    { "line", (uint8_t)SC_PP_DIR_LINE },
    { "pragma", (uint8_t)SC_PP_DIR_PRAGMA },
    { "elifdef", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "elifndef", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "warning", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "embed", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "include_next", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "__has_include", (uint8_t)SC_PP_DIR_UNSUPPORTED },
    { "__has_embed", (uint8_t)SC_PP_DIR_UNSUPPORTED },
};

#define SC_PP_DIRECTIVE_TABLE_COUNT \
    (sizeof(sc_pp_directive_table) / sizeof(sc_pp_directive_table[0]))

/*
 * Runs one directive whose '#' token is in hand. On return *have is
 * true when *term holds a token the caller must re process (the
 * terminator of the directive's logical line), false when an include
 * was opened and the caller must pull from the new active lexer.
 * Nesting directives run the same state machine inside and outside
 * skipped groups (only their evaluation is suppressed); every other
 * directive is silently swallowed while skipping (frozen contract).
 */
static SC_Status sc_pp_run_directive(SC_PpState *pp, const SC_Token *hash,
                                     bool *have, SC_Token *term)
{
    SC_Token name;
    SC_Token terminator;
    SC_Status status;
    uint8_t kind = 0u;
    bool matched = false;
    SC_String spelling = sc_pp_empty_view();
    size_t i;

    *have = false;
    *term = sc_pp_eof_token(pp);

    /* Macro argument guard (banner): a directive inside an argument
     * list is undefined per C23 and would destroy live engine state
     * (the #if dance); diagnose it and swallow the line. */
    if (pp->arg_collecting) {
        status = sc_lexer_next(pp->lexer, &name);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        sc_pp_diag_token(pp, &name,
                         "preprocessing directive inside macro arguments"
                         " is not supported");
        if (sc_pp_token_is_line_end(&name)) {
            *have = true;
            *term = name;
            return SC_OK;
        }
        status = sc_pp_consume_line(pp, &terminator);
        if (status != SC_OK) {
            return status;
        }
        *have = true;
        *term = terminator;
        return SC_OK;
    }

    status = sc_lexer_next(pp->lexer, &name);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (sc_pp_token_is_line_end(&name)) {
        /* Null directive: '#' alone at the line end is valid C. */
        *have = true;
        *term = name;
        return SC_OK;
    }

    /* Directive name classification (banner recognition rule). */
    if (name.kind == (uint16_t)SC_TOKEN_IDENTIFIER ||
        sc_token_is_keyword(name.kind)) {
        spelling = sc_pp_spell_of(pp, &name);
        for (i = 0u; i < SC_PP_DIRECTIVE_TABLE_COUNT; ++i) {
            size_t want = sc_pp_cstr_len(sc_pp_directive_table[i].name);
            if (spelling.length == want &&
                sc_memcmp(spelling.data, sc_pp_directive_table[i].name,
                          want) == 0) {
                kind = sc_pp_directive_table[i].kind;
                matched = true;
                break;
            }
        }
    }

    /* Nesting directives first: same state machine inside and
     * outside skipped groups (banner). */
    if (matched) {
        switch ((SC_PpDirectiveKind)kind) {
        case SC_PP_DIR_IF:
            status = sc_pp_do_if(pp, &name, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_IFDEF:
            status = sc_pp_do_ifdef(pp, &name, false, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_IFNDEF:
            status = sc_pp_do_ifdef(pp, &name, true, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_ELIF:
            status = sc_pp_do_elif(pp, &name, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_ELIFDEF:
            status = sc_pp_do_elif_unsupported(pp, &name, "elifdef",
                                               &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_ELIFNDEF:
            status = sc_pp_do_elif_unsupported(pp, &name, "elifndef",
                                               &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_ELSE:
            status = sc_pp_do_else(pp, &name, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        case SC_PP_DIR_ENDIF:
            status = sc_pp_do_endif(pp, &name, &terminator);
            if (status != SC_OK) {
                return status;
            }
            *have = true;
            *term = terminator;
            return SC_OK;
        default:
            break; /* non nesting: handled below */
        }
    }

    /* Non nesting directives: silently swallowed in skipped groups. */
    if (sc_pp_skipping(pp)) {
        status = sc_pp_consume_line(pp, &terminator);
        if (status != SC_OK) {
            return status;
        }
        *have = true;
        *term = terminator;
        return SC_OK;
    }

    if (matched && kind == (uint8_t)SC_PP_DIR_UNSUPPORTED) {
        char message[SC_PP_DIRECTIVE_MSG_MAX];
        size_t used = 0u;
        used = sc_pp_append_bytes(message, sizeof(message), used, "'#", 2u);
        used = sc_pp_append_bytes(message, sizeof(message), used,
                                  spelling.data, spelling.length);
        used = sc_pp_append_bytes(message, sizeof(message), used,
                                  "' is not supported",
                                  sc_pp_cstr_len("' is not supported"));
        {
            SC_String text;
            text.data = message;
            text.length = used;
            sc_pp_diag_message_token(pp, &name, text);
        }
        status = sc_pp_consume_line(pp, &terminator);
        if (status != SC_OK) {
            return status;
        }
        *have = true;
        *term = terminator;
        return SC_OK;
    }

    if (!matched) {
        sc_pp_diag_token(pp, &name, "invalid preprocessing directive");
        status = sc_pp_consume_line(pp, &terminator);
        if (status != SC_OK) {
            return status;
        }
        *have = true;
        *term = terminator;
        return SC_OK;
    }

    switch ((SC_PpDirectiveKind)kind) {
    case SC_PP_DIR_DEFINE:
        status = sc_pp_handle_define(pp, &name, &terminator);
        break;
    case SC_PP_DIR_UNDEF:
        status = sc_pp_handle_undef(pp, &name, &terminator);
        break;
    case SC_PP_DIR_INCLUDE: {
        bool opened = false;
        status = sc_pp_handle_include(pp, &name, &opened, &terminator);
        if (status == SC_OK && opened) {
            return SC_OK; /* *have stays false: pull from the include */
        }
        if (status == SC_OK) {
            *have = true;
            *term = terminator;
        }
        return status;
    }
    case SC_PP_DIR_ERROR:
        status = sc_pp_handle_error(pp, &name, &terminator);
        break;
    case SC_PP_DIR_LINE:
        status = sc_pp_handle_line(pp, hash, &name, &terminator);
        break;
    case SC_PP_DIR_PRAGMA:
        status = sc_pp_handle_pragma(pp, &name, &terminator);
        break;
    default:
        return SC_OK; /* unreachable: handled above */
    }

    if (status != SC_OK) {
        return status;
    }
    *have = true;
    *term = terminator;
    return SC_OK;
}

/* ---- the engine source callback ---------------------------------------------- */

/*
 * The main engine's token source (the outer loop of the whole
 * preprocessor). Pulls the ACTIVE lexer, pops includes at EOF,
 * executes directives at BOL '#', and hands out one token per call
 * with BOL flags preserved. The per directive scratch reset happens
 * here so every handler returns with no scratch residue.
 */
static SC_Status sc_pp_core_source(void *user, SC_Token *out)
{
    SC_PpState *pp = (SC_PpState *)user;
    SC_Token cur;
    bool have = false;
    SC_Status status;

    if (pp->eof_sticky) {
        *out = sc_pp_eof_token(pp);
        return SC_OK;
    }

    for (;;) {
        if (have) {
            have = false;
        } else {
            status = sc_lexer_next(pp->lexer, &cur);
            if (status != SC_OK) {
                pp->fatal = status;
                return status;
            }
        }

        if (cur.kind == (uint16_t)SC_TOKEN_EOF) {
            if (pp->include_count != 0u) {
                SC_PpInclude *top = &pp->includes[pp->include_count - 1u];
                uint32_t ended = top->file_id;
                sc_pp_report_unclosed(pp, ended);
                status = sc_lexer_resume(pp->lexer, &top->snapshot);
                if (status != SC_OK) {
                    pp->fatal = status;
                    return status;
                }
                pp->include_count--;
                /* Finish the #include directive line in the includer:
                 * the lexer was snapshotted right after the header
                 * name, so its tail must be pulled here and must not
                 * leak to the parser. */
                status = sc_lexer_next(pp->lexer, &cur);
                if (status != SC_OK) {
                    pp->fatal = status;
                    return status;
                }
                if (cur.kind != (uint16_t)SC_TOKEN_EOF &&
                    (cur.flags & SC_TOKEN_FLAG_BOL) == 0u) {
                    sc_pp_diag_token(pp, &cur,
                                     "extra tokens after the include"
                                     " header name");
                    for (;;) {
                        status = sc_lexer_next(pp->lexer, &cur);
                        if (status != SC_OK) {
                            pp->fatal = status;
                            return status;
                        }
                        if (cur.kind == (uint16_t)SC_TOKEN_EOF ||
                            (cur.flags & SC_TOKEN_FLAG_BOL) != 0u) {
                            break;
                        }
                    }
                }
                have = true;
                continue;
            }
            /* Main file EOF: sticky end of the translation unit. */
            if (!pp->eof_sticky) {
                sc_pp_report_unclosed(pp, pp->input.file_id);
                pp->eof_sticky = true;
            }
            sc_pp_reset_arg_mirror(pp);
            *out = cur;
            return SC_OK;
        }

        if ((cur.flags & SC_TOKEN_FLAG_BOL) != 0u &&
            cur.kind == (uint16_t)SC_TOKEN_HASH) {
            bool have_term = false;
            SC_Token term;
            status = sc_pp_run_directive(pp, &cur, &have_term, &term);
            sc_arena_reset(&pp->scratch); /* per directive line reset */
            if (status != SC_OK) {
                return status;
            }
            if (have_term) {
                cur = term;
                have = true;
            }
            continue;
        }

        /*
         * Skipped conditional group: the token is plain text of an
         * excluded branch. Directives were handled above (nesting
         * directives still run their state machine); every other
         * token is discarded here (C23 6.10.1: skipped group contents
         * are preprocessing tokens only, never delivered).
         */
        if (sc_pp_skipping(pp)) {
            continue;
        }

        /* Hand a source token to the engine: intern identifiers and
         * mirror argument collection (banner guard). */
        status = sc_pp_hand_out(pp, &cur);
        if (status != SC_OK) {
            return status;
        }
        *out = cur;
        return SC_OK;
    }
}

/* ---- CLI macro application (start sequence) ----------------------------------- */

typedef struct {
    SC_Token *tokens;
    size_t count;
    size_t cursor;
    SC_String replacement; /* backing bytes for the spell resolver */
} SC_PpCliSource;

/* Memory token source over the tokenized CLI replacement; the stream
 * repeats EOF forever (macro.h contract). */
static SC_Status sc_pp_cli_source(void *user, SC_Token *out)
{
    SC_PpCliSource *src = (SC_PpCliSource *)user;

    if (src->cursor < src->count) {
        *out = src->tokens[src->cursor];
        src->cursor++;
        return SC_OK;
    }
    out->kind = SC_TOKEN_EOF;
    out->flags = SC_TOKEN_FLAG_NONE;
    out->value = 0u;
    out->offset = 0u;
    out->length = 0u;
    out->file_id = 0u;
    return SC_OK;
}

/* Spell resolver slicing the replacement bytes at (offset, length). */
static SC_String sc_pp_cli_spell(void *user, const SC_Token *token)
{
    SC_PpCliSource *src = (SC_PpCliSource *)user;
    SC_String view;
    view.data = src->replacement.data + token->offset;
    view.length = token->length;
    return view;
}

/* True when the bytes form one ASCII identifier spelling. */
static bool sc_pp_is_identifier_bytes(SC_String name)
{
    size_t i;
    char c;

    if (name.length == 0u || name.length > (size_t)SC_PP_CLI_NAME_MAX ||
        name.data == NULL) {
        return false;
    }
    c = name.data[0];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')) {
        return false;
    }
    for (i = 1u; i < name.length; ++i) {
        c = name.data[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

/*
 * Applies the queued CLI defines and undefs in command line order.
 * Each define tokenizes its replacement with a TRANSIENT lexer over
 * the stored bytes (no lexer is live yet, so no snapshot is needed),
 * clears the BOL flags the lexer sets on the first token (the
 * synthetic stream has no line structure), and drives
 * sc_macro_define_from_stream with a memory token source (the
 * macro_test.c pattern). A failed define is diagnosed and skipped.
 */
static SC_Status sc_pp_apply_cli(SC_PpState *pp)
{
    size_t i;
    SC_Status status;

    for (i = 0u; i < pp->cli_define_count; ++i) {
        SC_PpCliDefine *def = &pp->cli_defines[i];
        SC_Token *tokens = NULL;
        size_t count = 0u;
        size_t capacity = 0u;
        SC_Bytes bytes;
        SC_LexerInput lexer_input;
        SC_Lexer *lexer;
        SC_PpCliSource src;
        uint32_t name_id = 0u;

        if (!sc_pp_is_identifier_bytes(def->name)) {
            sc_pp_diag_no_location(pp, "invalid command-line macro name");
            continue;
        }
        /* Effective replacement: "1" only for the bare "-D NAME"
         * form; an explicit empty replacement stays empty. */
        src.replacement = def->has_replacement
                              ? def->replacement
                              : sc_pp_cstr("1");
        bytes.data = src.replacement.data;
        bytes.length = src.replacement.length;
        lexer_input.file_id = pp->input.file_id;
        lexer_input.input = &bytes;
        lexer = sc_lexer_create(&lexer_input); /* no lexer is live yet */
        if (lexer == NULL) {
            pp->fatal = SC_OUT_OF_MEMORY;
            return pp->fatal;
        }
        for (;;) {
            SC_Token tok;
            status = sc_lexer_next(lexer, &tok);
            if (status != SC_OK) {
                sc_lexer_destroy(lexer);
                pp->fatal = status;
                return status;
            }
            if (tok.kind == (uint16_t)SC_TOKEN_EOF) {
                break;
            }
            if (count == capacity) {
                status = sc_pp_grow_array(&pp->scratch, sizeof(SC_Token),
                                          _Alignof(SC_Token), count,
                                          &capacity, (void **)&tokens);
                if (status != SC_OK) {
                    sc_lexer_destroy(lexer);
                    pp->fatal = status;
                    return status;
                }
            }
            /* The synthetic stream carries no line structure. */
            tok.flags &= (uint16_t)~SC_TOKEN_FLAG_BOL;
            tokens[count] = tok;
            count++;
        }
        sc_lexer_destroy(lexer);

        src.tokens = tokens;
        src.count = count;
        src.cursor = 0u;
        status = sc_interner_intern(pp->interner, def->name, &name_id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        status = sc_macro_define_from_stream(
            pp->table, def->name, false, NULL, 0u, sc_pp_cli_source, &src,
            sc_pp_cli_spell, &src, NULL);
        sc_arena_reset(&pp->scratch); /* the token array is transient */
        if (status != SC_OK) {
            if (status == SC_ERROR) {
                /* The engine already diagnosed its part; the core
                 * names the CLI define and continues. */
                sc_pp_diag_no_location(pp,
                                       "invalid command-line macro"
                                       " definition");
                continue;
            }
            pp->fatal = status;
            return status;
        }
    }

    for (i = 0u; i < pp->cli_undef_count; ++i) {
        uint32_t id = 0u;
        if (!sc_pp_is_identifier_bytes(pp->cli_undefs[i])) {
            sc_pp_diag_no_location(pp, "invalid command-line macro name");
            continue;
        }
        status = sc_interner_intern(pp->interner, pp->cli_undefs[i], &id);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
        status = sc_macro_undef(pp->table, id);
        if (status == SC_ERROR) {
            continue; /* not a macro: silently a no-op */
        }
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    return SC_OK;
}

/* ---- the start sequence ---------------------------------------------------- */

/*
 * Lazy start, run on the first sc_pp_next call (frozen contract):
 * interner, macro table, queued CLI defines, queued CLI undefs, the
 * main lexer, and the main expander, in exactly that order. The
 * expander MUST be created AFTER the CLI defines (so its table view
 * includes them) and destroyed before the table and interner.
 * Every failure path unwinds what was created and records the sticky
 * fatal status.
 */
static SC_Status sc_pp_start(SC_PpState *pp)
{
    SC_Interner *interner;
    SC_MacroTable *table;
    SC_LexerInput lexer_input;
    SC_Lexer *lexer;
    SC_Status status;

    interner = sc_interner_create();
    if (interner == NULL) {
        pp->fatal = SC_OUT_OF_MEMORY;
        return pp->fatal;
    }
    pp->interner = interner;

    table = sc_macro_table_create(interner);
    if (table == NULL) {
        sc_interner_destroy(NULL);
        pp->interner = NULL;
        pp->fatal = SC_OUT_OF_MEMORY;
        return pp->fatal;
    }
    pp->table = table;

    status = sc_pp_apply_cli(pp);
    if (status != SC_OK) {
        sc_macro_table_destroy(NULL);
        pp->table = NULL;
        sc_interner_destroy(NULL);
        pp->interner = NULL;
        return status;
    }

    lexer_input.file_id = pp->input.file_id;
    lexer_input.input = &pp->main_bytes;
    lexer = sc_lexer_create(&lexer_input);
    if (lexer == NULL) {
        sc_macro_table_destroy(NULL);
        pp->table = NULL;
        sc_interner_destroy(NULL);
        pp->interner = NULL;
        pp->fatal = SC_OUT_OF_MEMORY;
        return pp->fatal;
    }
    pp->lexer = lexer;

    status = sc_pp_recreate_main_expander(pp);
    if (status != SC_OK) {
        sc_lexer_destroy(pp->lexer);
        pp->lexer = NULL;
        sc_macro_table_destroy(NULL);
        pp->table = NULL;
        sc_interner_destroy(NULL);
        pp->interner = NULL;
        return status;
    }

    pp->started = true;
    return SC_OK;
}

/* ---- public interface (preprocessor.h) --------------------------------------- */

SC_Preprocessor *sc_pp_create(const SC_PreprocessorInput *input)
{
    SC_PpState *pp = &sc_pp_instance;

    if (input == NULL || input->path.data == NULL ||
        input->path.length == 0u || input->file_id == 0u) {
        return NULL;
    }
    if (pp->live) {
        sc_pp_destroy(NULL); /* repeated create: release first */
    }

    if (sc_arena_init(&pp->arena, 0u, 0u) != SC_OK) {
        return NULL;
    }
    if (sc_arena_init(&pp->scratch, 0u, 0u) != SC_OK) {
        sc_arena_destroy(&pp->arena);
        return NULL;
    }

    pp->input = *input;
    if (input->input != NULL && input->input->data != NULL) {
        pp->main_bytes = *input->input;
    } else {
        /* Empty main file: the manager maps empty files as
         * {NULL, 0}; substitute the static one byte view so the
         * lexer accepts it (banner). */
        pp->main_bytes.data = sc_pp_empty_file_bytes;
        pp->main_bytes.length = 0u;
    }
    pp->mgr = sc_source_create(); /* singleton; the caller registered
                                     * the main file before us */
    if (pp->mgr == NULL) {
        sc_arena_destroy(&pp->scratch);
        sc_arena_destroy(&pp->arena);
        return NULL;
    }

    pp->fatal = SC_OK;
    pp->error_count = 0u;
    pp->token_count = 0u;
    pp->started = false;
    pp->eof_sticky = false;
    pp->live = true;
    return (SC_Preprocessor *)pp;
}

void sc_pp_destroy(SC_Preprocessor *handle)
{
    SC_PpState *pp = &sc_pp_instance;

    (void)handle; /* single instance: the handle is not the state */
    if (!pp->live) {
        return;
    }
    /* Include mappings are NOT unmapped here: they belong to the
     * process wide source manager singleton, which unmaps at its own
     * destroy (banner storage decision). */
    if (pp->started || pp->table != NULL || pp->interner != NULL) {
        if (pp->started || pp->expander != NULL) {
            sc_macro_expand_destroy(NULL); /* expander BEFORE the rest */
        }
        if (pp->table != NULL) {
            sc_macro_table_destroy(NULL);
        }
        if (pp->interner != NULL) {
            sc_interner_destroy(NULL);
        }
    }
    if (pp->lexer != NULL) {
        sc_lexer_destroy(pp->lexer);
    }
    sc_arena_destroy(&pp->scratch);
    sc_arena_destroy(&pp->arena);
    sc_memset(pp, 0, sizeof(*pp)); /* resets live and every field */
}

SC_Status sc_pp_next(SC_Preprocessor *handle, SC_Token *out)
{
    SC_PpState *pp = &sc_pp_instance;
    SC_Status status;

    if (handle == NULL || out == NULL || !pp->live) {
        return SC_INVALID_ARGUMENT;
    }
    if (pp->fatal != SC_OK) {
        return pp->fatal; /* sticky resource failure */
    }
    if (!pp->started) {
        status = sc_pp_start(pp);
        if (status != SC_OK) {
            return status;
        }
    }

    status = sc_macro_expand_next(pp->expander, out);
    if (status == SC_OUT_OF_MEMORY || status == SC_LIMIT_EXCEEDED) {
        pp->fatal = status; /* sticky across later calls */
        return status;
    }
    if (status == SC_ERROR) {
        /*
         * Frozen preprocessor.h contract: every token, including
         * diagnostic errors already emitted through sc_diag_emit,
         * returns SC_OK; the engine resynchronizes on later calls.
         * The caller keeps draining, so resource state (the argument
         * collection mirror) is reset for clean recovery.
         */
        pp->error_count++;
        sc_pp_reset_arg_mirror(pp);
        return SC_OK;
    }
    if (status != SC_OK) {
        return status;
    }
    if (out->kind != (uint16_t)SC_TOKEN_EOF) {
        pp->token_count++;
    }
    return SC_OK;
}

void sc_pp_arena_stats(const SC_Preprocessor *handle, size_t *used,
                       size_t *reserved, size_t *peak, size_t *trimmed)
{
    const SC_PpState *pp = &sc_pp_instance;

    if (used != NULL) {
        *used = 0u;
    }
    if (reserved != NULL) {
        *reserved = 0u;
    }
    if (peak != NULL) {
        *peak = 0u;
    }
    if (trimmed != NULL) {
        *trimmed = 0u;
    }
    if (handle == NULL || !pp->live) {
        return;
    }
    if (used != NULL) {
        *used = sc_arena_occupied_bytes(&pp->arena) +
                sc_arena_occupied_bytes(&pp->scratch);
    }
    if (reserved != NULL) {
        *reserved = sc_arena_reserved_bytes(&pp->arena) +
                    sc_arena_reserved_bytes(&pp->scratch);
    }
    if (peak != NULL) {
        *peak = sc_arena_peak_used_bytes(&pp->arena) +
                sc_arena_peak_used_bytes(&pp->scratch);
    }
    if (trimmed != NULL) {
        *trimmed = sc_arena_trimmed_bytes(&pp->arena) +
                   sc_arena_trimmed_bytes(&pp->scratch);
    }
}

uint32_t sc_pp_error_count(const SC_Preprocessor *handle)
{
    const SC_PpState *pp = &sc_pp_instance;
    if (handle == NULL || !pp->live) {
        return 0u;
    }
    return pp->error_count;
}

uint32_t sc_pp_token_count(const SC_Preprocessor *handle)
{
    const SC_PpState *pp = &sc_pp_instance;
    if (handle == NULL || !pp->live) {
        return 0u;
    }
    return pp->token_count;
}

SC_Status sc_pp_add_include_path(SC_Preprocessor *handle, SC_String path)
{
    SC_PpState *pp = &sc_pp_instance;
    SC_String copy;
    SC_Status status;

    if (handle == NULL || !pp->live || pp->started ||
        (path.data == NULL && path.length != 0u)) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_pp_copy_string(pp, path, &copy);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (pp->include_path_count == pp->include_path_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_String),
                                  _Alignof(SC_String),
                                  pp->include_path_count,
                                  &pp->include_path_capacity,
                                  (void **)&pp->include_paths);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    pp->include_paths[pp->include_path_count] = copy;
    pp->include_path_count++;
    return SC_OK;
}

/*
 * Replacement convention (preprocessor.c banner): replacement.data ==
 * NULL encodes the "-D NAME" form and defines the macro to "1";
 * a non NULL slice (including an empty one) is the exact "-D
 * NAME=VALUE" replacement. The slices are copied into pp->arena.
 */
SC_Status sc_pp_define_cli(SC_Preprocessor *handle, SC_String name,
                           SC_String replacement)
{
    SC_PpState *pp = &sc_pp_instance;
    SC_PpCliDefine entry;
    SC_Status status;

    if (handle == NULL || !pp->live || pp->started || name.data == NULL ||
        name.length == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_pp_copy_string(pp, name, &entry.name);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    /* Encode the form explicitly: an explicit replacement may be
     * empty ("NAME="), while the bare name form means "1". The
     * copied replacement slice of an empty value collapses to
     * {NULL, 0}, so the flag carries the distinction. */
    entry.has_replacement = replacement.data != NULL;
    if (replacement.data != NULL && replacement.length != 0u) {
        status = sc_pp_copy_string(pp, replacement, &entry.replacement);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    } else {
        entry.replacement = sc_pp_empty_view();
    }
    if (pp->cli_define_count == pp->cli_define_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_PpCliDefine),
                                  _Alignof(SC_PpCliDefine),
                                  pp->cli_define_count,
                                  &pp->cli_define_capacity,
                                  (void **)&pp->cli_defines);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    pp->cli_defines[pp->cli_define_count] = entry;
    pp->cli_define_count++;
    return SC_OK;
}

SC_Status sc_pp_undef_cli(SC_Preprocessor *handle, SC_String name)
{
    SC_PpState *pp = &sc_pp_instance;
    SC_String copy;
    SC_Status status;

    if (handle == NULL || !pp->live || pp->started || name.data == NULL ||
        name.length == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_pp_copy_string(pp, name, &copy);
    if (status != SC_OK) {
        pp->fatal = status;
        return status;
    }
    if (pp->cli_undef_count == pp->cli_undef_capacity) {
        status = sc_pp_grow_array(&pp->arena, sizeof(SC_String),
                                  _Alignof(SC_String), pp->cli_undef_count,
                                  &pp->cli_undef_capacity,
                                  (void **)&pp->cli_undefs);
        if (status != SC_OK) {
            pp->fatal = status;
            return status;
        }
    }
    pp->cli_undefs[pp->cli_undef_count] = copy;
    pp->cli_undef_count++;
    return SC_OK;
}

/*
 * Delegates to sc_source_locate, then applies the newest #line
 * adjustment of the file whose adjustment point is at or before the
 * offset. The backward scan is bounded by adj_count and each step
 * moves one record back; records of other files are skipped.
 */
SC_Status sc_pp_locate(const SC_Preprocessor *handle, uint32_t file_id,
                       uint64_t offset, uint32_t *line, uint32_t *column)
{
    const SC_PpState *pp = &sc_pp_instance;
    SC_Status status;
    size_t i;

    if (handle == NULL || line == NULL || column == NULL || !pp->live) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_source_locate(pp->mgr, file_id, offset, line, column);
    if (status != SC_OK) {
        return status;
    }
    i = pp->adj_count;
    while (i != 0u) {
        const SC_PpLineAdj *adj = &pp->adjs[i - 1u];
        if (adj->file_id == file_id && adj->hash_offset <= offset) {
            int64_t adjusted = (int64_t)*line + adj->delta;
            if (adjusted < 1) {
                adjusted = 1; /* C23 line numbers are at least 1 */
            }
            if (adjusted > (int64_t)UINT32_MAX) {
                adjusted = (int64_t)UINT32_MAX;
            }
            *line = (uint32_t)adjusted;
            break;
        }
        i--;
    }
    return SC_OK;
}

SC_Status sc_pp_spelling(const SC_Preprocessor *handle, const SC_Token *token,
                         SC_String *out)
{
    SC_PpState *pp = &sc_pp_instance;

    if (handle == NULL || token == NULL || out == NULL || !pp->live) {
        return SC_INVALID_ARGUMENT;
    }
    *out = sc_pp_spell_of(pp, token);
    if (out->data == NULL) {
        return SC_INVALID_ARGUMENT; /* unresolvable file id or range */
    }
    return SC_OK;
}

bool sc_pp_in_skipped_group(const SC_Preprocessor *handle)
{
    const SC_PpState *pp = &sc_pp_instance;
    if (handle == NULL || !pp->live) {
        return false;
    }
    return sc_pp_skipping(pp);
}

SC_Interner *sc_pp_interner(SC_Preprocessor *handle)
{
    SC_PpState *pp = &sc_pp_instance;

    /*
     * The documented M4 accessor (preprocessor.h contract extension):
     * the borrowed interner created by the start sequence, never a
     * fresh one. NULL pp is rejected; the handle is the singleton
     * cast, so a live check plus the field read is the whole work.
     */
    if (handle == NULL || !pp->live) {
        return NULL;
    }
    return pp->interner; /* NULL until the start sequence ran */
}
