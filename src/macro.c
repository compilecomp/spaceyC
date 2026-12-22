#include "macro.h"

#include "interner.h"
#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/hash.h"
#include "scstd/memory.h"
#include "scstd/string.h"

#include <stddef.h>
/*
 * Macro table and expansion engine (design sections 2.2 macro
 * ownership, 3.6 nesting, 4.8 storage reuse; C23 6.10).
 *
 * ============ ARENA LIFETIME (brief rule 6) =========================
 *
 * SC_MacroTable owns five arena roles, all translation unit
 * lifetime:
 *   - map_buckets_a / map_buckets_b: alternating bucket arenas of
 *     the wrapped scstd map (interner id -> record array index);
 *   - map_entries: the scstd map's entry storage;
 *   - records_arena: append only macro records, body and parameter
 *     arrays, and the body arrays built during defines;
 *   - spellings_arena: copy once storage for punctuator, literal,
 *     stringized, and pasted spellings.
 *
 * SC_MacroExpander owns ONE scratch arena for all expansion work:
 * argument tokens, per invocation substituted bodies, pasted
 * spellings, and work stack frames. The discipline:
 *   - every invocation marks the scratch arena before collecting
 *     arguments; the frame pushed for the invocation records the
 *     mark;
 *   - when a frame drains (cursor reaches end) it pops, and when it
 *     is the LAST frame of its invocation the arena rewinds to the
 *     invocation mark recorded by the oldest live frame (the
 *     outermost), releasing arguments and substituted bodies;
 *   - therefore NOTHING per expansion survives after the last token
 *     of that expansion is delivered. Memory grows with the ACTIVE
 *     expansion chain only, never with history.
 *
 * Why existing storage cannot serve: argument tokens must live while
 * their substitution is rescanned but MUST die with the invocation.
 * The table arenas are translation unit lifetime; keeping per
 * invocation copies there would grow without bound across a
 * translation unit, which the streaming rule forbids (design 2.2).
 *
 * ============ WORK STACK AND BLUE PAINT (design 3.6) ================
 *
 * Expansion is a work list of frames, not host recursion. A frame
 * is one token span being rescanned plus its substitution context.
 * The stack is an arena grown array: a chain of DISTINCT macros may
 * be arbitrarily long (brief: work stack growable, not fixed 64).
 * Only SIMULTANEOUS blue paint is bounded: the blue array holds the
 * interner ids of macros whose expansions are active; capacity 64.
 * Pushing a 65th distinct simultaneously active macro id emits
 * "macro expansion nesting too deep" and returns SC_LIMIT_EXCEEDED.
 * Repeated ids do not consume new slots: an id already painted blue
 * stays suppressed without growing the set (C23 6.10.5.4: a macro
 * painted blue during its own expansion is never re expanded).
 *
 * ============ COMPLEXITY (ACS 24.1) ==================================
 *
 *   - sc_macro_lookup: expected O(1), one hash probe, no allocation.
 *   - sc_macro_define_from_stream: O(body tokens); the identical
 *     redefinition compare is O(old body + new body) worst case.
 *   - Argument collection: O(argument tokens) with a paren depth
 *     counter (a uint32, not a stack).
 *   - sc_macro_expand_next: amortized O(1) per delivered token; one
 *     invocation costs O(body + argument tokens). Worst case total
 *     output is quadratic in nesting depth per the C23 rules; the
 *     scratch arena never grows past the active chain because
 *     frames rewind on pop.
 *
 * No stdio, no malloc, no VLA, no input controlled recursion. All
 * loops are bounded by arena array counts; all size arithmetic is
 * checked.
 */

#define SC_MACRO_BLUE_CAPACITY 64u   /* simultaneous blue paint bound */
#define SC_MACRO_INITIAL_BUCKETS 64u /* scstd map initial buckets */
#define SC_MACRO_INITIAL_ENTRIES 64u /* scstd map initial entries */
#define SC_MACRO_STACK_INITIAL 16u   /* work stack frame capacity */

/*
 * Byte bound for one stringize or paste spelling, and for one
 * source token spelling copied into the table. Matches the brief's
 * max path constant (4096). A longer spelling reports
 * SC_LIMIT_EXCEEDED.
 */
#define SC_MACRO_SPELLING_MAX 4096u

/*
 * Internal flag (no overlap with SC_TOKEN_FLAG_*): the token's
 * spelling bytes live in the EXPANDER scratch arena (argument
 * pass through literals) instead of the table spelling arena.
 * The bit is stripped before any token reaches the output, so the
 * public protocol (offsets reference the table spelling arena)
 * always holds. Substitution copies such spellings into the table
 * arena once, when the token enters a body buffer.
 */
#define SC_MACRO_FLAG_SCRATCH_SPELLING ((uint16_t)1u << 14)

typedef struct {
    uint32_t start; /* first token index of the argument inside the
                       invocation's raw token array */
    uint32_t count; /* tokens in this argument; 0 allowed */
} SC_MacroArgSpan;

/* Pending function like invocation, scratch allocated above the
 * invocation mark. One record per invocation alive on the stack.
 * ARG frames reference it while pre-expanding its arguments; the
 * BODY frame of the finished invocation reads the expanded
 * buffers through the substitution result. */
typedef struct SC_Invocation {
    const SC_MacroRecord *macro;
    SC_MacroArgSpan *spans;      /* param_count raw argument spans */
    SC_MacroToken *raw;          /* raw argument token storage */
    SC_MacroToken **expanded;    /* param_count expanded argument
                                    buffers, filled by ARG frames */
    uint32_t *expanded_counts;   /* token count of each buffer */
    uint32_t arg_count;          /* == macro->param_count once
                                    collected */
    uint32_t raw_count;          /* tokens in raw */
    uint32_t args_done;          /* arguments fully pre-expanded */
    size_t stack_base;           /* stack depth below the first ARG
                                    frame of this invocation; error
                                    cleanup pops down to it */
} SC_Invocation;

typedef enum {
    SC_MACRO_FRAME_BODY = 1, /* rescanning a substituted body; the
                                frame's macro is painted blue */
    SC_MACRO_FRAME_ARG   = 2 /* pre-expanding one raw argument into
                                its capture buffer */
} SC_MacroFrameKind;

/*
 * One work stack frame: a token span being rescanned plus its
 * context. BODY frames carry the painted macro id; ARG frames carry
 * the pending invocation, the argument index, and the capture
 * buffer that receives every token expanded while this frame is the
 * topmost ARG frame on the stack.
 */
typedef struct {
    const SC_MacroToken *tokens; /* the span being rescanned */
    uint32_t count;              /* tokens in the span */
    uint32_t cursor;             /* next index to deliver */
    uint32_t blue_id;            /* BODY: painted macro id; ARG: 0 */
    uint16_t kind;               /* SC_MacroFrameKind */
    uint16_t reserved;
    SC_Invocation *inv;          /* ARG: the pending invocation */
    uint32_t arg_index;          /* ARG: which argument this frame
                                    pre-expands */
    SC_MacroToken *buf;          /* ARG: capture buffer base */
    uint32_t buf_count;          /* ARG: tokens captured so far */
    uint32_t buf_capacity;       /* ARG: buffer capacity */
} SC_MacroFrame;

typedef struct SC_MacroTable {
    SC_Interner *interner;    /* borrowed; MUST outlive the table */
    SC_Map map;               /* interner id -> record array index */
    SC_Arena map_buckets_a;
    SC_Arena map_buckets_b;
    SC_Arena map_entries;
    SC_Arena records_arena;   /* records + bodies + param arrays */
    SC_Arena spellings_arena; /* owned non identifier spellings */
    SC_MacroRecord *records;  /* append only; the map stores array
                                 INDEXES so record array growth needs
                                 no re keying */
    size_t record_count;
    size_t record_capacity;
    size_t spellings_off;     /* bump cursor of spellings_arena */
    const char *spellings_base; /* first byte of the spelling arena's
                                   first block; stable while live */
    bool live;
} SC_MacroTableImpl;

typedef struct SC_MacroExpander {
    SC_MacroTable *table;
    SC_MacroTokenSource source;
    void *source_user;
    SC_SpellingFn spell;
    void *spell_user;
    SC_RelexFn relex;
    void *relex_user;
    SC_Arena scratch;   /* expansion work arena; one mark per live
                           invocation, rewound when it drains */
    const char *scratch_base; /* first allocated byte of the scratch
                                 arena; stable while live; SCRATCH_
                                 SPELLING offsets index from here */
    SC_MacroFrame *stack; /* work stack; grown in scratch */
    size_t stack_count;
    size_t stack_capacity;
    uint32_t blue[SC_MACRO_BLUE_CAPACITY]; /* simultaneously active
                                              macro interner ids */
    uint32_t blue_count;
    SC_Token pending;   /* one token lookahead slot */
    bool pending_valid;
    bool eof_seen;      /* source returned EOF once */
    SC_Status fatal;    /* sticky resource failure status */
    bool live;
} SC_MacroExpanderImpl;

/* Single instance of each driver, lexer pattern: handles are typed
 * pointers to the static state. One table and one expander at a
 * time; the core drives one translation unit stream. */
static SC_MacroTableImpl sc_macro_table_instance;
static SC_MacroExpanderImpl sc_macro_expander_instance;

/* ---- shared small helpers --------------------------------------------- */

static size_t sc_macro_cstr_len(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static void sc_macro_diag(const char *message)
{
    SC_SourceLocation location;
    SC_String text;
    /* The core owns real locations; engine diagnostics carry the
     * null location and the core surfaces its own. */
    location.file_id = 0u;
    location.line = 0u;
    location.column = 0u;
    text.data = message;
    text.length = sc_macro_cstr_len(message);
    sc_diag_emit(SC_DIAG_ERROR, location, text);
}

/* ---- spelling arena ----------------------------------------------------- */

/* Copies one spelling into the table's spelling arena. Returns the
 * offset; false on the byte bound or arena failure. */
static bool sc_macro_table_copy_spelling(SC_MacroTableImpl *mt,
                                         SC_String spelling,
                                         uint32_t *offset_out)
{
    char *copy;

    if (spelling.length > (size_t)SC_MACRO_SPELLING_MAX) {
        return false;
    }
    copy = (char *)sc_arena_alloc(&mt->spellings_arena, spelling.length, 1u);
    if (copy == NULL) {
        return false;
    }
    sc_memcpy(copy, spelling.data, spelling.length);
    *offset_out = (uint32_t)mt->spellings_off;
    mt->spellings_off += spelling.length;
    return true;
}

bool sc_macro_intern_spelling(SC_MacroTable *table, SC_String spelling,
                              uint32_t *offset)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;

    if (table == NULL || offset == NULL || !mt->live ||
        (spelling.data == NULL && spelling.length != 0u)) {
        return false;
    }
    return sc_macro_table_copy_spelling(mt, spelling, offset);
}

/* ---- table create/destroy ------------------------------------------------ */

SC_MacroTable *sc_macro_table_create(SC_Interner *interner)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;

    if (interner == NULL) {
        return NULL;
    }
    if (mt->live) {
        sc_macro_table_destroy(NULL); /* repeated create: release first */
    }

    if (sc_arena_init(&mt->map_buckets_a, 0u, 0u) != SC_OK ||
        sc_arena_init(&mt->map_buckets_b, 0u, 0u) != SC_OK ||
        sc_arena_init(&mt->map_entries, 0u, 0u) != SC_OK ||
        sc_arena_init(&mt->records_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&mt->spellings_arena, 0u, 0u) != SC_OK) {
        return NULL;
    }

    if (sc_map_init(&mt->map, &mt->map_buckets_a, &mt->map_buckets_b,
                    &mt->map_entries, SC_MACRO_INITIAL_BUCKETS,
                    SC_MACRO_INITIAL_ENTRIES) != SC_OK) {
        return NULL;
    }

    {
        size_t record_bytes;
        if (!sc_checked_mul((size_t)SC_MACRO_INITIAL_ENTRIES,
                            sizeof(SC_MacroRecord), &record_bytes)) {
            return NULL;
        }
        mt->records = (SC_MacroRecord *)sc_arena_alloc_zero(
            &mt->records_arena, record_bytes, _Alignof(SC_MacroRecord));
        if (mt->records == NULL) {
            return NULL;
        }
        mt->record_capacity = SC_MACRO_INITIAL_ENTRIES;
    }

    mt->record_count = 0u;
    mt->interner = interner;
    mt->spellings_off = 0u;
    mt->spellings_base = (const char *)sc_arena_alloc(&mt->spellings_arena,
                                                      1u, 1u);
    if (mt->spellings_base == NULL) {
        return NULL;
    }
    /* The 1 byte anchor pins the first block so spelling offsets are
     * addresses into a stable base; spellings_off counts bytes from
     * the first ALLOCATED byte, so the anchor byte is index 0 and
     * never handed out. */
    mt->spellings_off = 1u;
    mt->live = true;
    return (SC_MacroTable *)mt;
}

void sc_macro_table_destroy(SC_MacroTable *table)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!mt->live) {
        return;
    }
    sc_arena_destroy(&mt->map_buckets_a);
    sc_arena_destroy(&mt->map_buckets_b);
    sc_arena_destroy(&mt->map_entries);
    sc_arena_destroy(&mt->records_arena);
    sc_arena_destroy(&mt->spellings_arena);
    mt->records = NULL;
    mt->record_count = 0u;
    mt->record_capacity = 0u;
    mt->spellings_off = 0u;
    mt->spellings_base = NULL;
    mt->interner = NULL;
    mt->live = false;
}

const SC_MacroRecord *sc_macro_lookup(const SC_MacroTable *table,
                                      uint32_t name_id)
{
    const SC_MacroTableImpl *mt = &sc_macro_table_instance;
    size_t index;

    (void)table; /* single instance: the handle is not the state */
    if (!mt->live || name_id == 0u) {
        return NULL;
    }
    index = sc_map_find(&mt->map, name_id);
    if (index == SIZE_MAX || index >= mt->record_count) {
        return NULL; /* second check is defensive only: the map and
                        the array cannot disagree by construction */
    }
    return &mt->records[index];
}

SC_Status sc_macro_undef(SC_MacroTable *table, uint32_t name_id)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;

    (void)table; /* single instance: the handle is not the state */
    if (!mt->live || name_id == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (sc_map_remove(&mt->map, name_id) != SC_OK) {
        return SC_ERROR; /* no such macro */
    }
    return SC_OK;
}

size_t sc_macro_count(const SC_MacroTable *table)
{
    const SC_MacroTableImpl *mt = &sc_macro_table_instance;

    (void)table; /* single instance: the handle is not the state */
    return mt->live ? sc_map_count(&mt->map) : 0u;
}

/* ---- definition parsing ------------------------------------------------- */

/* Parameter index of an interner id, or SC_MACRO_NO_PARAM. Bounded
 * by param_count, which the core already bounded while lexing the
 * directive line. */
static int32_t sc_macro_param_index(const uint32_t *params,
                                    uint32_t param_count, uint32_t id)
{
    uint32_t i;

    for (i = 0u; i < param_count; ++i) {
        if (params[i] == id) {
            return (int32_t)i;
        }
    }
    return SC_MACRO_NO_PARAM;
}

/*
 * Spelling bytes of one owned token: identifiers read the interner,
 * everything else reads the table's spelling arena. The view is
 * borrowed; callers copy when the bytes must outlive the record's
 * arenas (they never need to: records live as long as the table).
 */
static SC_String sc_macro_owned_spelling(const SC_MacroTableImpl *mt,
                                         const SC_MacroToken *token)
{
    SC_String spelling;

    if (token->kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        return sc_interner_spelling(mt->interner, (uint32_t)token->value);
    }
    spelling.data = (const char *)mt->spellings_base + token->spelling_off;
    spelling.length = token->length;
    return spelling;
}

/*
 * True when a candidate definition is token identical to the stored
 * one per C23 6.10.3p2. Identifiers compare by interner ID; other
 * tokens compare kind, flags, spelling bytes, and parameter
 * positions. Whitespace is not stored in any SC_MacroToken, so
 * whitespace transparency holds by construction.
 */
static bool sc_macro_definitions_identical(
    const SC_MacroTableImpl *mt,
    const SC_MacroRecord *old,
    const SC_MacroToken *new_body,
    size_t new_count,
    bool new_function_like,
    uint32_t new_param_count)
{
    size_t i;

    if (old->body_count != new_count ||
        old->function_like != new_function_like ||
        old->param_count != new_param_count) {
        return false;
    }
    for (i = 0u; i < new_count; ++i) {
        const SC_MacroToken *a = &old->body[i];
        const SC_MacroToken *b = &new_body[i];
        if (a->kind != b->kind || a->flags != b->flags ||
            a->param_index != b->param_index || a->value != b->value ||
            a->length != b->length) {
            return false;
        }
        if (!sc_str_equal(sc_macro_owned_spelling(mt, a),
                          sc_macro_owned_spelling(mt, b))) {
            return false;
        }
    }
    return true;
}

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
    SC_Token *terminator)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    SC_ArenaMark body_mark;
    SC_MacroToken *body = NULL;
    size_t body_count = 0u;
    size_t body_capacity = 0u;
    SC_Token tok;
    SC_Status status;
    uint32_t name_id = 0u;
    size_t existing;

    if (table == NULL || source == NULL || spell == NULL ||
        (params == NULL && param_count != 0u) ||
        (name_spelling.data == NULL && name_spelling.length != 0u) ||
        !mt->live) {
        return SC_INVALID_ARGUMENT;
    }

    /* Intern the macro name. */
    status = sc_interner_intern(mt->interner, name_spelling, &name_id);
    if (status != SC_OK) {
        return status;
    }

    /* Parse the replacement list. The body array lives in the
     * records arena from a mark; every failure path rewinds to it so
     * a rejected define leaves no partial body behind. */
    body_mark = sc_arena_mark(&mt->records_arena);

    for (;;) {
        SC_MacroToken owned;

        status = source(source_user, &tok);
        if (status != SC_OK) {
            sc_arena_rewind(&mt->records_arena, body_mark);
            return status;
        }
        if (tok.kind == SC_TOKEN_EOF ||
            (tok.flags & SC_TOKEN_FLAG_BOL) != 0u) {
            break; /* terminator: handed back below, not consumed */
        }

        /* Grow the body array (doubling, checked). */
        if (body_count == body_capacity) {
            size_t new_capacity;
            size_t new_bytes;
            SC_MacroToken *new_body;
            if (body_capacity > (SIZE_MAX >> 1u)) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_LIMIT_EXCEEDED;
            }
            new_capacity = body_capacity == 0u ? (size_t)8u
                                               : body_capacity << 1u;
            if (!sc_checked_mul(new_capacity, sizeof(SC_MacroToken),
                                &new_bytes)) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_OUT_OF_MEMORY;
            }
            new_body = (SC_MacroToken *)sc_arena_alloc(
                &mt->records_arena, new_bytes, _Alignof(SC_MacroToken));
            if (new_body == NULL) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_OUT_OF_MEMORY;
            }
            if (body_count != 0u) {
                sc_memcpy(new_body, body, body_count * sizeof(SC_MacroToken));
            }
            body = new_body;
            body_capacity = new_capacity;
        }

        /* Materialize the owned token (design 2.2 ownership). */
        if (tok.kind == SC_TOKEN_IDENTIFIER) {
            uint32_t id;
            SC_String spelling;
            if (tok.value != 0u) {
                id = (uint32_t)tok.value; /* core already interned it */
            } else {
                spelling = spell(spell_user, &tok);
                status = sc_interner_intern(mt->interner, spelling, &id);
                if (status != SC_OK) {
                    sc_arena_rewind(&mt->records_arena, body_mark);
                    return status;
                }
            }
            owned.kind = SC_TOKEN_IDENTIFIER;
            owned.flags = SC_TOKEN_FLAG_NONE;
            owned.value = id;
            owned.spelling_off = 0u;
            owned.length =
                (uint32_t)sc_interner_spelling(mt->interner, id).length;
            owned.param_index = sc_macro_param_index(params, param_count, id);
        } else {
            uint32_t off = 0u;
            SC_String spelling = spell(spell_user, &tok);
            if (spelling.length > (size_t)SC_MACRO_SPELLING_MAX) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_LIMIT_EXCEEDED;
            }
            if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return spelling.length > (size_t)SC_MACRO_SPELLING_MAX
                           ? SC_LIMIT_EXCEEDED
                           : SC_OUT_OF_MEMORY;
            }
            owned.kind = tok.kind;
            owned.flags = tok.flags &
                          (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                     SC_TOKEN_FLAG_PREFIXED);
            owned.value = 0u;
            owned.spelling_off = off;
            owned.length = tok.length;
            owned.param_index = SC_MACRO_NO_PARAM;
        }
        body[body_count] = owned;
        ++body_count;
    }

    /* C23 6.10.3 constraint validation. */
    {
        size_t i;
        for (i = 0u; i < body_count; ++i) {
            if (body[i].kind == (uint16_t)SC_TOKEN_HASHHASH &&
                (i == 0u || i + 1u == body_count)) {
                sc_macro_diag("'##' must not appear at the start or end"
                              " of a replacement list");
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_ERROR;
            }
            if (body[i].kind == (uint16_t)SC_TOKEN_HASH) {
                if (!function_like) {
                    /* C23 leaves a lone '#' in an object like macro
                     * undefined behavior; diagnosed as an error. */
                    sc_macro_diag("'#' is not valid in an object like"
                                  " macro replacement list");
                    sc_arena_rewind(&mt->records_arena, body_mark);
                    return SC_ERROR;
                }
                if (i + 1u == body_count ||
                    body[i + 1u].param_index == SC_MACRO_NO_PARAM ||
                    body[i + 1u].kind != (uint16_t)SC_TOKEN_IDENTIFIER) {
                    sc_macro_diag("'#' must be followed by a macro"
                                  " parameter");
                    sc_arena_rewind(&mt->records_arena, body_mark);
                    return SC_ERROR;
                }
            }
        }
    }

    /* Redefinition rule (C23 6.10.3p2). */
    existing = sc_map_find(&mt->map, name_id);
    if (existing != SIZE_MAX && existing < mt->record_count) {
        const SC_MacroRecord *old = &mt->records[existing];
        if (!sc_macro_definitions_identical(mt, old, body, body_count,
                                            function_like, param_count)) {
            sc_macro_diag("macro redefined with a different replacement"
                          " list");
            sc_arena_rewind(&mt->records_arena, body_mark);
            return SC_ERROR;
        }
        /* Identical redefinition: allowed; drop the fresh copy. The
         * spellings it copied stay in the arena (bounded, reclaimed
         * at destroy) and the original record is kept. */
        sc_arena_rewind(&mt->records_arena, body_mark);
        if (terminator != NULL) {
            *terminator = tok;
        }
        return SC_OK;
    }

    /* Commit: grow the record array when full. The map stores array
     * indexes, so growth needs no re keying. */
    if (mt->record_count == mt->record_capacity) {
        size_t new_capacity;
        size_t record_bytes;
        SC_MacroRecord *new_records;
        if (mt->record_capacity > (SIZE_MAX >> 1u)) {
            sc_arena_rewind(&mt->records_arena, body_mark);
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = mt->record_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_MacroRecord),
                            &record_bytes)) {
            sc_arena_rewind(&mt->records_arena, body_mark);
            return SC_OUT_OF_MEMORY;
        }
        new_records = (SC_MacroRecord *)sc_arena_alloc_zero(
            &mt->records_arena, record_bytes, _Alignof(SC_MacroRecord));
        if (new_records == NULL) {
            sc_arena_rewind(&mt->records_arena, body_mark);
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(new_records, mt->records,
                  mt->record_count * sizeof(SC_MacroRecord));
        mt->records = new_records;
        mt->record_capacity = new_capacity;
    }

    {
        SC_MacroRecord *record = &mt->records[mt->record_count];
        record->body = body;
        record->body_count = body_count;
        record->name_id = name_id;
        record->param_count = param_count;
        record->function_like = function_like;
        record->variadic = false; /* wave 2: never variadic */
        if (param_count != 0u) {
            size_t param_bytes;
            uint32_t *owned_params;
            if (!sc_checked_mul((size_t)param_count, sizeof(uint32_t),
                                &param_bytes)) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_OUT_OF_MEMORY;
            }
            owned_params = (uint32_t *)sc_arena_alloc(
                &mt->records_arena, param_bytes, _Alignof(uint32_t));
            if (owned_params == NULL) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_OUT_OF_MEMORY;
            }
            sc_memcpy(owned_params, params, param_bytes);
            record->params = owned_params;
        } else {
            record->params = NULL;
        }
    }

    status = sc_map_insert(&mt->map, name_id, (uint32_t)mt->record_count);
    if (status != SC_OK) {
        sc_arena_rewind(&mt->records_arena, body_mark);
        return status;
    }
    mt->record_count++;
    if (terminator != NULL) {
        *terminator = tok;
    }
    return SC_OK;
}

/* ---- expansion engine --------------------------------------------------- */

/* True when macro id is painted blue right now. Linear scan of the
 * blue array; capacity is the documented constant 64. */
static bool sc_macro_is_blue(const SC_MacroExpanderImpl *ex, uint32_t id)
{
    uint32_t i;

    for (i = 0u; i < ex->blue_count; ++i) {
        if (ex->blue[i] == id) {
            return true;
        }
    }
    return false;
}

/* Pulls the next source token, serving the pending slot first. The
 * engine never pulls a source token twice: peek stages into pending
 * and the next pull consumes it. */
static SC_Status sc_macro_source_pull(SC_MacroExpanderImpl *ex,
                                      SC_Token *out)
{
    if (ex->pending_valid) {
        *out = ex->pending;
        ex->pending_valid = false;
        return SC_OK;
    }
    return ex->source(ex->source_user, out);
}

/* Peeks the next source token without consuming it. */
static SC_Status sc_macro_source_peek(SC_MacroExpanderImpl *ex,
                                      SC_Token *out)
{
    if (ex->pending_valid) {
        *out = ex->pending;
        return SC_OK;
    }
    {
        SC_Status status = ex->source(ex->source_user, &ex->pending);
        if (status != SC_OK) {
            return status;
        }
    }
    ex->pending_valid = true;
    *out = ex->pending;
    return SC_OK;
}

/* Grows the work stack by doubling in the scratch arena (design
 * 3.6: input nesting uses growable arena stacks, never recursion
 * and never a fixed depth limit). Frames are preserved by copy. */
static SC_Status sc_macro_stack_grow(SC_MacroExpanderImpl *ex)
{
    size_t new_capacity;
    size_t new_bytes;
    SC_MacroFrame *new_stack;

    if (ex->stack_capacity > (SIZE_MAX >> 1u)) {
        return SC_LIMIT_EXCEEDED;
    }
    new_capacity = ex->stack_capacity == 0u
                       ? (size_t)SC_MACRO_STACK_INITIAL
                       : ex->stack_capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_MacroFrame), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_stack = (SC_MacroFrame *)sc_arena_alloc(&ex->scratch, new_bytes,
                                                _Alignof(SC_MacroFrame));
    if (new_stack == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    if (ex->stack_count != 0u) {
        sc_memcpy(new_stack, ex->stack,
                  ex->stack_count * sizeof(SC_MacroFrame));
    }
    ex->stack = new_stack;
    ex->stack_capacity = new_capacity;
    return SC_OK;
}

/* Pushes a frame. Returns resource status; never fails on a plain
 * BODY push of a non blue id (suppressed ids take no blue slot). */
static SC_Status sc_macro_frame_push(SC_MacroExpanderImpl *ex,
                                     const SC_MacroToken *tokens,
                                     uint32_t count,
                                     uint32_t blue_id,
                                     uint16_t kind,
                                     SC_Invocation *inv,
                                     uint32_t arg_index,
                                     SC_MacroToken *buf,
                                     uint32_t buf_capacity)
{
    if (ex->stack_count == ex->stack_capacity) {
        SC_Status growth = sc_macro_stack_grow(ex);
        if (growth != SC_OK) {
            return growth;
        }
    }
    if (kind == SC_MACRO_FRAME_BODY && blue_id != 0u &&
        !sc_macro_is_blue(ex, blue_id)) {
        if (ex->blue_count >= SC_MACRO_BLUE_CAPACITY) {
            sc_macro_diag("macro expansion nesting too deep");
            return SC_LIMIT_EXCEEDED;
        }
        ex->blue[ex->blue_count] = blue_id;
        ex->blue_count++;
    }
    {
        SC_MacroFrame *frame = &ex->stack[ex->stack_count];
        frame->tokens = tokens;
        frame->count = count;
        frame->cursor = 0u;
        frame->blue_id = kind == SC_MACRO_FRAME_BODY ? blue_id : 0u;
        frame->kind = kind;
        frame->reserved = 0u;
        frame->inv = inv;
        frame->arg_index = arg_index;
        frame->buf = buf;
        frame->buf_count = 0u;
        frame->buf_capacity = buf_capacity;
    }
    ex->stack_count++;
    return SC_OK;
}

/*
 * Pops the top frame. BODY frames unpaint their macro id. When the
 * pop empties the stack, the scratch arena resets to the outermost
 * invocation boundary (or the arena start), which is the operation
 * boundary rewind of the arena lifetime discipline above.
 */
static void sc_macro_frame_pop(SC_MacroExpanderImpl *ex)
{
    SC_MacroFrame *top = &ex->stack[ex->stack_count - 1u];
    uint32_t blue_id = top->blue_id;

    ex->stack_count--;
    if (ex->stack_count == 0u) {
        sc_arena_reset(&ex->scratch);
        ex->stack = NULL;
        ex->stack_capacity = 0u;
    }
    if (blue_id != 0u) {
        uint32_t i;
        for (i = 0u; i < ex->blue_count; ++i) {
            if (ex->blue[i] == blue_id) {
                ex->blue[i] = ex->blue[ex->blue_count - 1u];
                ex->blue_count--;
                break;
            }
        }
    }
}

/*
 * Spelling of an owned token. SCRATCH_SPELLING tokens read the
 * expander scratch arena; all others read the table arena or the
 * interner. The view is borrowed; callers copy when keeping it.
 */
static SC_String sc_macro_owned_spelling_ex(SC_MacroExpanderImpl *ex,
                                            const SC_MacroToken *token)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    SC_String spelling;

    if (token->kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        return sc_interner_spelling(sc_macro_table_instance.interner,
                                    (uint32_t)token->value);
    }
    if ((token->flags & SC_MACRO_FLAG_SCRATCH_SPELLING) != 0u) {
        spelling.data = ex->scratch_base + token->spelling_off;
    } else {
        spelling.data = mt->spellings_base + token->spelling_off;
    }
    spelling.length = token->length;
    return spelling;
}

/* Emits an owned token as an output SC_Token. Internal flags are
 * stripped; BOL is never set on macro owned output (a token that
 * begins a logical line always comes from the source stream). */
static void sc_macro_emit_owned(const SC_MacroToken *token, SC_Token *out)
{
    out->kind = token->kind;
    out->flags = token->flags &
                 (uint16_t)~(SC_MACRO_FLAG_SCRATCH_SPELLING |
                             SC_MACRO_FLAG_PLACEMARKER |
                             SC_TOKEN_FLAG_BOL);
    out->value = token->value;
    out->file_id = SC_MACRO_FILE_ID;
    out->offset = (uint64_t)token->spelling_off;
    out->length = token->length;
}

/*
 * Grows an ARG frame capture buffer in the scratch arena (doubling,
 * checked). Tokens already captured are preserved by copy.
 */
static SC_Status sc_macro_buf_grow(SC_MacroExpanderImpl *ex,
                                   SC_MacroFrame *frame)
{
    size_t new_capacity;
    size_t new_bytes;
    SC_MacroToken *new_buf;

    /* buf_capacity is uint32; doubling cannot pass SIZE_MAX/2 on a
     * 32 bit or wider size_t, so only the mul needs checking. */
    new_capacity = frame->buf_capacity == 0u
                       ? (size_t)8u
                       : (size_t)frame->buf_capacity << 1u;
    if (!sc_checked_mul(new_capacity, sizeof(SC_MacroToken), &new_bytes)) {
        return SC_OUT_OF_MEMORY;
    }
    new_buf = (SC_MacroToken *)sc_arena_alloc(&ex->scratch, new_bytes,
                                              _Alignof(SC_MacroToken));
    if (new_buf == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    if (frame->buf_count != 0u) {
        sc_memcpy(new_buf, frame->buf,
                  (size_t)frame->buf_count * sizeof(SC_MacroToken));
    }
    frame->buf = new_buf;
    frame->buf_capacity = (uint32_t)new_capacity;
    return SC_OK;
}

/* Appends one token to the topmost ARG frame's capture buffer. */
static SC_Status sc_macro_buf_append(SC_MacroExpanderImpl *ex,
                                     SC_MacroFrame *frame,
                                     const SC_MacroToken *token)
{
    if (frame->buf_count == frame->buf_capacity) {
        SC_Status growth = sc_macro_buf_grow(ex, frame);
        if (growth != SC_OK) {
            return growth;
        }
    }
    frame->buf[frame->buf_count] = *token;
    frame->buf_count++;
    return SC_OK;
}

/*
 * Materializes one pulled SOURCE token into an owned SC_MacroToken.
 * Identifiers intern (or take) their id and reference the interner;
 * every other kind copies its spelling into the EXPANDER scratch
 * arena (argument tokens live only for the invocation) and is
 * marked SCRATCH_SPELLING. Substitution copies scratch spellings
 * into the table arena once when a token enters a substituted body
 * that may outlive the invocation, so the arena split stays sound.
 */
static SC_Status sc_macro_own_source_token(SC_MacroExpanderImpl *ex,
                                           const SC_Token *tok,
                                           SC_MacroToken *out)
{
    if (tok->kind == SC_TOKEN_IDENTIFIER) {
        uint32_t id;
        if (tok->value != 0u) {
            id = (uint32_t)tok->value;
        } else {
            SC_String spelling = ex->spell(ex->spell_user, tok);
            SC_Status status = sc_interner_intern(
                sc_macro_table_instance.interner, spelling, &id);
            if (status != SC_OK) {
                return status;
            }
        }
        out->kind = SC_TOKEN_IDENTIFIER;
        out->flags = SC_TOKEN_FLAG_NONE;
        out->value = id;
        out->spelling_off = 0u;
        out->length =
            (uint32_t)sc_interner_spelling(
                sc_macro_table_instance.interner, id).length;
        out->param_index = SC_MACRO_NO_PARAM;
        return SC_OK;
    }
    {
        SC_String spelling = ex->spell(ex->spell_user, tok);
        char *copy;
        if (spelling.length > (size_t)SC_MACRO_SPELLING_MAX) {
            return SC_LIMIT_EXCEEDED;
        }
        copy = (char *)sc_arena_alloc(&ex->scratch, spelling.length, 1u);
        if (copy == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(copy, spelling.data, spelling.length);
        out->kind = tok->kind;
        out->flags = (tok->flags & (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                              SC_TOKEN_FLAG_PREFIXED)) |
                     SC_MACRO_FLAG_SCRATCH_SPELLING;
        out->value = 0u;
        out->spelling_off = (uint32_t)(copy - ex->scratch_base);
        out->length = tok->length;
        out->param_index = SC_MACRO_NO_PARAM;
    }
    return SC_OK;
}


/*
 * Closes the current raw argument span [current_start, collected)
 * into the span array, growing it in the scratch arena. Both comma
 * and the final ')' route through here so the growth code exists
 * exactly once.
 */
static SC_Status sc_macro_span_push(SC_MacroExpanderImpl *ex,
                                    SC_MacroArgSpan **spans,
                                    uint32_t *span_count,
                                    uint32_t *span_capacity,
                                    uint32_t collected,
                                    uint32_t current_start)
{
    if (*span_count == *span_capacity) {
        size_t new_cap;
        size_t new_bytes;
        SC_MacroArgSpan *new_spans;
        /* span_capacity is uint32; doubling is checked against
         * SIZE_MAX through the multiply below. */
        new_cap = *span_capacity == 0u ? (size_t)8u
                                       : (size_t)*span_capacity << 1u;
        if (!sc_checked_mul(new_cap, sizeof(SC_MacroArgSpan), &new_bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        new_spans = (SC_MacroArgSpan *)sc_arena_alloc(
            &ex->scratch, new_bytes, _Alignof(SC_MacroArgSpan));
        if (new_spans == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        if (*span_count != 0u) {
            sc_memcpy(new_spans, *spans,
                      (size_t)*span_count * sizeof(SC_MacroArgSpan));
        }
        *spans = new_spans;
        *span_capacity = (uint32_t)new_cap;
    }
    (*spans)[*span_count].start = current_start;
    (*spans)[*span_count].count = collected - current_start;
    ++*span_count;
    return SC_OK;
}

/*
 * Collects the RAW arguments of one function like invocation (C23
 * 6.10.5.1). Called with '(' already peeked in the pending slot;
 * consumes it. The paren depth is a plain uint32 counter, NOT a
 * stack (design 3.6): only the collected token array grows, in the
 * scratch arena above the invocation mark. A comma at depth 1
 * closes an argument; '(' ')' at any depth participate in the
 * count so nested parens protect their commas; the closing ')' at
 * depth 0 ends the list. Boundary tokens are syntax, never
 * argument tokens. Empty arguments are legal (count 0 spans).
 *
 * After collection the argument count MUST equal the parameter
 * count (C23 6.10.5.1 constraint); the empty pair () is ONE empty
 * argument for a one parameter macro. The caller then pushes ARG
 * frames to pre-expand each argument per C23 6.10.5.1.
 */
static SC_Status sc_macro_collect_args(SC_MacroExpanderImpl *ex,
                                       const SC_MacroRecord *macro,
                                       SC_Invocation *inv)
{
    SC_Token tok;
    uint32_t depth = 1u; /* the peeked '(' counts as open */
    uint32_t collected = 0u;
    uint32_t raw_capacity = 0u;
    uint32_t span_capacity = 0u;
    uint32_t span_count = 0u;
    uint32_t current_start = 0u;
    SC_MacroToken *raw = NULL;
    SC_MacroArgSpan *spans = NULL;
    SC_Status status;

    /* Consume the peeked '('. */
    status = sc_macro_source_pull(ex, &tok);
    if (status != SC_OK) {
        return status;
    }

    for (;;) {
        status = sc_macro_source_pull(ex, &tok);
        if (status != SC_OK) {
            return status;
        }
        if (tok.kind == SC_TOKEN_EOF) {
            sc_macro_diag("unterminated macro invocation");
            return SC_ERROR;
        }

        /* Depth FIRST: the closing ')' at depth 0 and the comma at
         * depth 1 are syntax and are never materialized. */
        if (tok.kind == SC_TOKEN_RPAREN) {
            --depth;
            if (depth == 0u) {
                break; /* final argument closed below */
            }
        } else if (tok.kind == SC_TOKEN_LPAREN) {
            ++depth;
        } else if (tok.kind == SC_TOKEN_COMMA && depth == 1u) {
            status = sc_macro_span_push(ex, &spans, &span_count,
                                        &span_capacity, collected,
                                        current_start);
            if (status != SC_OK) {
                return status;
            }
            current_start = collected;
            continue;
        }

        /* Grow the raw token array (doubling, checked). */
        if (collected == raw_capacity) {
            size_t new_cap;
            size_t new_bytes;
            SC_MacroToken *new_raw;
            /* raw_capacity is uint32; doubling cannot exceed
             * SIZE_MAX/2 on a 32 bit or wider size_t, so only the
             * multiply needs checking. */
            new_cap = raw_capacity == 0u ? (size_t)16u
                                         : (size_t)raw_capacity << 1u;
            if (!sc_checked_mul(new_cap, sizeof(SC_MacroToken),
                                &new_bytes)) {
                return SC_OUT_OF_MEMORY;
            }
            new_raw = (SC_MacroToken *)sc_arena_alloc(
                &ex->scratch, new_bytes, _Alignof(SC_MacroToken));
            if (new_raw == NULL) {
                return SC_OUT_OF_MEMORY;
            }
            if (collected != 0u) {
                sc_memcpy(new_raw, raw,
                          (size_t)collected * sizeof(SC_MacroToken));
            }
            raw = new_raw;
            raw_capacity = (uint32_t)new_cap;
        }

        status = sc_macro_own_source_token(ex, &tok, &raw[collected]);
        if (status != SC_OK) {
            return status;
        }
        ++collected;
    }

    /* Close the final argument (before the closing ')'). */
    status = sc_macro_span_push(ex, &spans, &span_count, &span_capacity,
                                collected, current_start);
    if (status != SC_OK) {
        return status;
    }

    /* Argument count constraint (C23 6.10.5.1). */
    if (span_count != macro->param_count) {
        sc_macro_diag("macro invoked with the wrong number of arguments");
        return SC_ERROR;
    }

    inv->spans = spans;
    inv->raw = raw;
    inv->raw_count = collected;
    inv->arg_count = span_count;
    return SC_OK;
}

/*
 * Builds a stringize literal (C23 6.10.3.2) for the argument at
 * span index p. Spelling: leading/trailing argument whitespace is
 * already gone (the collector only kept tokens), internal
 * whitespace between argument tokens collapses to ONE space, and
 * every " and \ inside token spellings is escaped. The built bytes
 * (WITH enclosing quotes) are stored in the TABLE spelling arena:
 * a stringize result may feed a ## paste and the emitted token's
 * offset must reference stable storage (protocol section), so it
 * cannot live in the invocation scratch.
 *
 * PREFIXED survives from the argument's first token when present.
 * Returns false only on resource limits (byte bound, arena).
 */
static bool sc_macro_stringize(SC_MacroExpanderImpl *ex,
                               const SC_Invocation *inv, uint32_t p,
                               SC_MacroToken *out)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    char buf[SC_MACRO_SPELLING_MAX];
    size_t used = 0u;
    uint32_t i;
    bool wrote_any = false;

    if (used + 1u >= sizeof(buf)) {
        return false;
    }
    buf[used++] = '"';

    for (i = 0u; i < inv->expanded_counts[p]; ++i) {
        const SC_MacroToken *token = &inv->expanded[p][i];
        SC_String spelling = sc_macro_owned_spelling_ex(ex, token);
        size_t j;
        if (wrote_any) {
            if (used + 1u >= sizeof(buf)) {
                return false;
            }
            buf[used++] = ' '; /* single space between tokens */
        }
        for (j = 0u; j < spelling.length; ++j) {
            char c = spelling.data[j];
            if (c == '"' || c == '\\') {
                if (used + 2u >= sizeof(buf)) {
                    return false;
                }
                buf[used++] = '\\';
            } else if (used + 1u >= sizeof(buf)) {
                return false;
            }
            buf[used++] = c;
        }
        wrote_any = true;
    }

    if (used + 2u > sizeof(buf)) {
        return false;
    }
    buf[used++] = '"';
    /* out->length below counts the closing quote; the NUL is not
     * part of the literal. */

    {
        SC_String result;
        uint32_t off = 0u;
        result.data = buf;
        result.length = used;
        if (!sc_macro_table_copy_spelling(mt, result, &off)) {
            return false;
        }
        out->kind = (uint16_t)SC_TOKEN_STRING_CONST;
        out->flags = inv->expanded_counts[p] != 0u
                         ? (inv->expanded[p][0].flags &
                            (uint16_t)SC_TOKEN_FLAG_PREFIXED)
                         : SC_TOKEN_FLAG_NONE;
        out->value = 0u;
        out->spelling_off = off;
        out->length = (uint32_t)used;
        out->param_index = SC_MACRO_NO_PARAM;
    }
    return true;
}

/*
 * Pastes two spellings (C23 6.10.3.3): join, re-lex through the
 * core callback, keep the joined spelling in the TABLE arena (the
 * emitted token needs a stable offset). Placemarker operands
 * (either side) yield the OTHER operand unchanged; two
 * placemarkers yield a placemarker. The re-lexed token kind and
 * flags come from the callback; the joined bytes are authoritative
 * for the stored spelling. When the callback reports a multi token
 * or invalid spelling the engine diagnoses the invalid paste.
 */
static SC_Status sc_macro_paste(SC_MacroExpanderImpl *ex,
                                const SC_MacroToken *left,
                                const SC_MacroToken *right,
                                SC_MacroToken *out)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    bool left_mark = (left->flags & SC_MACRO_FLAG_PLACEMARKER) != 0u;
    bool right_mark = (right->flags & SC_MACRO_FLAG_PLACEMARKER) != 0u;

    if (left_mark && right_mark) {
        *out = *left;
        return SC_OK;
    }
    if (left_mark) {
        *out = *right;
        return SC_OK;
    }
    if (right_mark) {
        *out = *left;
        return SC_OK;
    }

    {
        SC_String ls = sc_macro_owned_spelling_ex(ex, left);
        SC_String rs = sc_macro_owned_spelling_ex(ex, right);
        char joined[SC_MACRO_SPELLING_MAX];
        size_t total;
        SC_String spelling;
        SC_Token relexed;
        uint32_t off = 0u;

        if (ls.length > (size_t)SC_MACRO_SPELLING_MAX ||
            rs.length > (size_t)SC_MACRO_SPELLING_MAX ||
            !sc_checked_add(ls.length, rs.length, &total) ||
            total > (size_t)SC_MACRO_SPELLING_MAX) {
            sc_macro_diag("pasting forms an invalid token");
            return SC_ERROR;
        }
        if (total != 0u) {
            sc_memcpy(joined, ls.data, ls.length);
            sc_memcpy(joined + ls.length, rs.data, rs.length);
        }
        spelling.data = joined;
        spelling.length = total;

        if (ex->relex == NULL) {
            sc_macro_diag("pasting forms an invalid token");
            return SC_ERROR;
        }
        if (ex->relex(ex->relex_user, spelling, &relexed) != SC_OK ||
            relexed.kind == SC_TOKEN_EOF ||
            relexed.kind == SC_TOKEN_ERROR) {
            sc_macro_diag("pasting forms an invalid token");
            return SC_ERROR;
        }

        if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
            return SC_OUT_OF_MEMORY;
        }
        out->kind = relexed.kind;
        out->flags = relexed.flags &
                     (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                SC_TOKEN_FLAG_PREFIXED);
        out->value = relexed.kind == (uint16_t)SC_TOKEN_IDENTIFIER
                         ? relexed.value
                         : 0u;
        out->spelling_off = off;
        out->length = (uint32_t)total;
        out->param_index = SC_MACRO_NO_PARAM;
        /* When the paste produces an identifier the interner id it
         * carries MUST be valid: re-lex the callback's token value
         * is trusted per the SC_RelexFn contract (the core sets
         * value for identifiers it interns). */
    }
    return SC_OK;
}

/*
 * Promotes one token entering a substituted body: SCRATCH_SPELLING
 * bytes are copied once into the TABLE arena and the scratch flag
 * is cleared, so the body frame never references the invocation
 * scratch that may rewind while the frame is alive.
 */
static bool sc_macro_promote_copy(SC_MacroExpanderImpl *ex,
                                  SC_MacroToken *token)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    uint32_t off = 0u;

    if ((token->flags & SC_MACRO_FLAG_SCRATCH_SPELLING) == 0u) {
        return true; /* table arena or interner backed already */
    }
    {
        SC_String spelling = sc_macro_owned_spelling_ex(ex, token);
        if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
            return false;
        }
    }
    token->spelling_off = off;
    token->flags &= (uint16_t)~SC_MACRO_FLAG_SCRATCH_SPELLING;
    return true;
}


/*
 * Substitutes one invocation whose arguments are fully
 * pre-expanded (C23 6.10.5.3): one pass over the body, parameters
 * replaced by their expanded argument buffers, # stringizes its
 * parameter, ## merges neighbors with placemarker semantics for
 * empty operands. SCRATCH_SPELLING argument tokens entering the
 * result are copied ONCE into the table arena so the result frame
 * is independent of the invocation scratch lifetimes. The result
 * buffer is allocated in the scratch arena with the exact token
 * count from a counting pass, so its address is stable.
 */
static SC_Status sc_macro_substitute(SC_MacroExpanderImpl *ex,
                                     SC_Invocation *inv,
                                     SC_MacroToken **body_out,
                                     uint32_t *body_count_out)
{
    const SC_MacroRecord *macro = inv->macro;
    const SC_MacroToken *body = macro->body;
    size_t body_count = macro->body_count;
    SC_MacroToken *result = NULL;
    size_t result_count = 0u;
    size_t i;

    /* Counting pass: parameters contribute their expanded count,
     * # contributes one, ## contributes none. */
    {
        size_t need = 0u;
        for (i = 0u; i < body_count; ++i) {
            if (body[i].kind == (uint16_t)SC_TOKEN_HASH) {
                ++i;
                ++need;
            } else if (body[i].kind == (uint16_t)SC_TOKEN_HASHHASH) {
                /* merges */
            } else if (body[i].param_index != SC_MACRO_NO_PARAM) {
                need += inv->expanded_counts[body[i].param_index];
            } else {
                ++need;
            }
        }
        if (need > (size_t)UINT32_MAX) {
            return SC_LIMIT_EXCEEDED;
        }
        if (need != 0u) {
            size_t bytes;
            if (!sc_checked_mul(need, sizeof(SC_MacroToken), &bytes)) {
                return SC_OUT_OF_MEMORY;
            }
            result = (SC_MacroToken *)sc_arena_alloc(
                &ex->scratch, bytes, _Alignof(SC_MacroToken));
            if (result == NULL) {
                return SC_OUT_OF_MEMORY;
            }
        }
    }

    /* Fill pass. */
    for (i = 0u; i < body_count; ++i) {
        if (body[i].kind == (uint16_t)SC_TOKEN_HASH) {
            /* # param: validated at define time. */
            SC_MacroToken stringized;
            if (!sc_macro_stringize(ex, inv,
                                    (uint32_t)body[i + 1u].param_index,
                                    &stringized)) {
                return SC_OUT_OF_MEMORY;
            }
            result[result_count++] = stringized;
            ++i; /* consume the parameter token */
            continue;
        }
        if (body[i].kind == (uint16_t)SC_TOKEN_HASHHASH) {
            /* Merge into the previous result token (## is never
             * first: define validation). Right operand below. */
            SC_MacroToken right;
            ++i;
            /* i now indexes the ## right operand (never last). */
            if (body[i].param_index != SC_MACRO_NO_PARAM) {
                uint32_t p = (uint32_t)body[i].param_index;
                if (inv->expanded_counts[p] == 0u) {
                    /* Empty argument: placemarker right operand. */
                    right.kind = (uint16_t)SC_TOKEN_ERROR;
                    right.flags = SC_MACRO_FLAG_PLACEMARKER;
                    right.value = 0u;
                    right.spelling_off = 0u;
                    right.length = 0u;
                    right.param_index = SC_MACRO_NO_PARAM;
                } else {
                    uint32_t k;
                    for (k = 0u; k + 1u < inv->expanded_counts[p]; ++k) {
                        SC_MacroToken copy = inv->expanded[p][k];
                        if (!sc_macro_promote_copy(ex, &copy)) {
                            return SC_OUT_OF_MEMORY;
                        }
                        result[result_count++] = copy;
                    }
                    right = inv->expanded[p][inv->expanded_counts[p] - 1u];
                }
            } else {
                right = body[i];
            }
            {
                SC_MacroToken merged;
                SC_Status paste_status =
                    sc_macro_paste(ex, &result[result_count - 1u],
                                   &right, &merged);
                if (paste_status != SC_OK) {
                    return paste_status;
                }
                /* The paste may have produced a placemarker; keep
                 * it in the buffer: the emit path strips them, and
                 * a following ## still needs it as its left. */
                result[result_count - 1u] = merged;
            }
            continue;
        }
        if (body[i].param_index != SC_MACRO_NO_PARAM) {
            uint32_t p = (uint32_t)body[i].param_index;
            uint32_t k;
            for (k = 0u; k < inv->expanded_counts[p]; ++k) {
                SC_MacroToken copy = inv->expanded[p][k];
                if (!sc_macro_promote_copy(ex, &copy)) {
                    return SC_OUT_OF_MEMORY;
                }
                result[result_count++] = copy;
            }
            continue;
        }
        {
            SC_MacroToken copy = body[i];
            if (!sc_macro_promote_copy(ex, &copy)) {
                return SC_OUT_OF_MEMORY;
            }
            result[result_count++] = copy;
        }
    }

    *body_out = result;
    *body_count_out = (uint32_t)result_count;
    return SC_OK;
}


/* ---- expander create/destroy -------------------------------------------- */

SC_MacroExpander *sc_macro_expand_create(
    SC_MacroTable *table,
    SC_MacroTokenSource source,
    void *source_user,
    SC_SpellingFn spell,
    void *spell_user,
    SC_RelexFn relex,
    void *relex_user)
{
    SC_MacroExpanderImpl *ex = &sc_macro_expander_instance;
    SC_MacroTableImpl *mt = &sc_macro_table_instance;

    if (table == NULL || source == NULL || spell == NULL || !mt->live) {
        return NULL;
    }
    if (ex->live) {
        sc_macro_expand_destroy(NULL); /* repeated create: release first */
    }

    if (sc_arena_init(&ex->scratch, 0u, 0u) != SC_OK) {
        return NULL;
    }
    /* Anchor byte: pins the first block and defines offset 0 so
     * SCRATCH_SPELLING offsets index from a stable base. */
    ex->scratch_base = (const char *)sc_arena_alloc(&ex->scratch, 1u, 1u);
    if (ex->scratch_base == NULL) {
        return NULL;
    }

    ex->table = table;
    ex->source = source;
    ex->source_user = source_user;
    ex->spell = spell;
    ex->spell_user = spell_user;
    ex->relex = relex;
    ex->relex_user = relex_user;
    ex->stack = NULL;
    ex->stack_count = 0u;
    ex->stack_capacity = 0u;
    ex->blue_count = 0u;
    ex->pending_valid = false;
    ex->eof_seen = false;
    ex->fatal = SC_OK;
    ex->live = true;
    return (SC_MacroExpander *)ex;
}

void sc_macro_expand_destroy(SC_MacroExpander *expander)
{
    SC_MacroExpanderImpl *ex = &sc_macro_expander_instance;

    (void)expander; /* single instance: the handle is not the state */
    if (!ex->live) {
        return;
    }
    sc_arena_destroy(&ex->scratch);
    ex->stack = NULL;
    ex->stack_count = 0u;
    ex->stack_capacity = 0u;
    ex->blue_count = 0u;
    ex->scratch_base = NULL;
    ex->live = false;
}

/* ---- invocation lifecycle ------------------------------------------------ */

static SC_Status sc_macro_arg_frame_done(SC_MacroExpanderImpl *ex,
                                         SC_Invocation *inv,
                                         uint32_t arg_index,
                                         SC_MacroToken *buf,
                                         uint32_t buf_count);

/*
 * Begins a function like invocation: the macro name token is in
 * hand and the peeked next token is '('. Allocates the invocation
 * record in the scratch arena, collects raw arguments, then pushes
 * the first ARG frame to pre-expand argument 0. When the last
 * argument finishes, the finisher substitutes and pushes the BODY
 * frame (see sc_macro_arg_frame_done).
 */
static SC_Status sc_macro_begin_invoke(SC_MacroExpanderImpl *ex,
                                       const SC_MacroRecord *macro)
{
    SC_Invocation *inv;
    SC_Status status;

    inv = (SC_Invocation *)sc_arena_alloc_zero(
        &ex->scratch, sizeof(SC_Invocation), _Alignof(SC_Invocation));
    if (inv == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    inv->macro = macro;
    inv->stack_base = ex->stack_count;

    /* Per invocation expanded buffers: param_count pointers. */
    if (macro->param_count != 0u) {
        size_t bytes;
        if (!sc_checked_mul((size_t)macro->param_count,
                            sizeof(SC_MacroToken *), &bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        inv->expanded = (SC_MacroToken **)sc_arena_alloc_zero(
            &ex->scratch, bytes, _Alignof(SC_MacroToken *));
        if (inv->expanded == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        if (!sc_checked_mul((size_t)macro->param_count, sizeof(uint32_t),
                            &bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        inv->expanded_counts = (uint32_t *)sc_arena_alloc_zero(
            &ex->scratch, bytes, _Alignof(uint32_t));
        if (inv->expanded_counts == NULL) {
            return SC_OUT_OF_MEMORY;
        }
    }

    status = sc_macro_collect_args(ex, macro, inv);
    if (status != SC_OK) {
        /* The caller rewinds the scratch arena to the invocation
         * mark (sc_macro_expand_next does it). */
        return status;
    }

    /* Push ARG frame 0 (or straight to substitution for the empty
     * parameter list case, which collect_args already validated as
     * an argument count error). */
    if (macro->param_count == 0u) {
        /* No parameters: nothing to pre-expand; substitute from an
         * empty argument set. Unreachable in practice (the count
         * check in collect_args rejects () against 0 params with
         * the C23 empty-argument rule). */
        return sc_macro_arg_frame_done(ex, inv, 0u, NULL, 0u);
    }
    return sc_macro_frame_push(ex, inv->raw + inv->spans[0].start,
                               inv->spans[0].count, 0u,
                               SC_MACRO_FRAME_ARG, inv, 0u, NULL, 0u);
}

/*
 * Finishes pre-expansion of argument arg_index and either pushes
 * the next ARG frame or, after the last argument, substitutes and
 * pushes the invocation's BODY frame.
 */
static SC_Status sc_macro_arg_frame_done(SC_MacroExpanderImpl *ex,
                                         SC_Invocation *inv,
                                         uint32_t arg_index,
                                         SC_MacroToken *buf,
                                         uint32_t buf_count)
{
    uint32_t next_arg;

    /* Publish the captured buffer for this argument. */
    inv->expanded[arg_index] = buf;
    inv->expanded_counts[arg_index] = buf_count;

    next_arg = arg_index + 1u;
    if (next_arg < inv->arg_count) {
        return sc_macro_frame_push(
            ex, inv->raw + inv->spans[next_arg].start,
            inv->spans[next_arg].count, 0u, SC_MACRO_FRAME_ARG, inv,
            next_arg, NULL, 0u);
    }

    /* All arguments done: substitute and push the BODY frame. */
    {
        SC_MacroToken *body = NULL;
        uint32_t body_count = 0u;
        SC_Status status =
            sc_macro_substitute(ex, inv, &body, &body_count);
        if (status != SC_OK) {
            return status;
        }
        return sc_macro_frame_push(ex, body, body_count, inv->macro->name_id,
                                   SC_MACRO_FRAME_BODY, NULL, 0u, NULL, 0u);
    }
}

/*
 * Aborts an in flight invocation after a diagnosed error: pops ARG
 * frames down to the invocation's stack base and rewinds the
 * scratch arena to the invocation mark. Source pending tokens
 * survive (they are plain values). The core resynchronizes on the
 * next pull.
 */
static void sc_macro_abort_invoke(SC_MacroExpanderImpl *ex,
                                  SC_Invocation *inv)
{
    while (ex->stack_count > inv->stack_base &&
           ex->stack[ex->stack_count - 1u].kind ==
               SC_MACRO_FRAME_ARG) {
        ex->stack_count--;
    }
}

/* ---- the main loop ------------------------------------------------------ */

/*
 * Collects RAW arguments for a function like macro name found
 * INSIDE a frame span (argument pre-expansion or rescan): the
 * '(' and the argument tokens come from the frame's remaining
 * tokens, not from the source stream. Iterative with a uint32
 * paren depth counter (design 3.6); tokens are copied by value
 * into the scratch arena (SC_MacroToken records, spellings already
 * owned). frame->cursor MUST point at the '(' when called; on
 * success it points past the closing ')'.
 */
static SC_Status sc_macro_frame_collect_args(SC_MacroExpanderImpl *ex,
                                             SC_MacroFrame *frame,
                                             const SC_MacroRecord *macro,
                                             SC_Invocation *inv)
{
    uint32_t depth = 1u; /* the '(' at the cursor counts */
    uint32_t collected = 0u;
    uint32_t raw_capacity = 0u;
    uint32_t span_capacity = 0u;
    uint32_t span_count = 0u;
    uint32_t current_start = 0u;
    SC_MacroToken *raw = NULL;
    SC_MacroArgSpan *spans = NULL;
    SC_Status status;

    frame->cursor++; /* consume the '(' */

    while (frame->cursor < frame->count) {
        const SC_MacroToken *tok = &frame->tokens[frame->cursor];

        if (tok->kind == (uint16_t)SC_TOKEN_RPAREN) {
            --depth;
            if (depth == 0u) {
                frame->cursor++; /* past the ')' */
                break;
            }
        } else if (tok->kind == (uint16_t)SC_TOKEN_LPAREN) {
            ++depth;
        } else if (tok->kind == (uint16_t)SC_TOKEN_COMMA && depth == 1u) {
            status = sc_macro_span_push(ex, &spans, &span_count,
                                        &span_capacity, collected,
                                        current_start);
            if (status != SC_OK) {
                return status;
            }
            current_start = collected;
            frame->cursor++;
            continue; /* the comma is syntax, not an argument */
        }

        if (collected == raw_capacity) {
            size_t new_cap;
            size_t new_bytes;
            SC_MacroToken *new_raw;
            new_cap = raw_capacity == 0u ? (size_t)16u
                                         : (size_t)raw_capacity << 1u;
            if (!sc_checked_mul(new_cap, sizeof(SC_MacroToken),
                                &new_bytes)) {
                return SC_OUT_OF_MEMORY;
            }
            new_raw = (SC_MacroToken *)sc_arena_alloc(
                &ex->scratch, new_bytes, _Alignof(SC_MacroToken));
            if (new_raw == NULL) {
                return SC_OUT_OF_MEMORY;
            }
            if (collected != 0u) {
                sc_memcpy(new_raw, raw,
                          (size_t)collected * sizeof(SC_MacroToken));
            }
            raw = new_raw;
            raw_capacity = (uint32_t)new_cap;
        }
        raw[collected] = *tok;
        ++collected;
        frame->cursor++;
    }

    if (depth != 0u) {
        /* The frame ran out of tokens before the ')' . The C23 rule
         * would continue collecting from the following source
         * tokens; wave 2 protocol keeps frame spans self contained,
         * so this is diagnosed as an unterminated invocation. */
        sc_macro_diag("unterminated macro invocation");
        return SC_ERROR;
    }

    status = sc_macro_span_push(ex, &spans, &span_count, &span_capacity,
                                collected, current_start);
    if (status != SC_OK) {
        return status;
    }
    if (span_count != macro->param_count) {
        sc_macro_diag("macro invoked with the wrong number of arguments");
        return SC_ERROR;
    }

    inv->spans = spans;
    inv->raw = raw;
    inv->raw_count = collected;
    inv->arg_count = span_count;
    return SC_OK;
}

/*
 * Begins (or resumes) an in frame invocation: allocates the
 * invocation record, collects arguments from the frame stream, and
 * pushes ARG frame 0. Called with frame->cursor at the '('.
 */
static SC_Status sc_macro_frame_begin_invoke(SC_MacroExpanderImpl *ex,
                                             SC_MacroFrame *frame,
                                             const SC_MacroRecord *macro)
{
    SC_Invocation *inv;
    SC_Status status;

    inv = (SC_Invocation *)sc_arena_alloc_zero(
        &ex->scratch, sizeof(SC_Invocation), _Alignof(SC_Invocation));
    if (inv == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    inv->macro = macro;
    inv->stack_base = ex->stack_count - 1u; /* above the name's frame */

    if (macro->param_count != 0u) {
        size_t bytes;
        if (!sc_checked_mul((size_t)macro->param_count,
                            sizeof(SC_MacroToken *), &bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        inv->expanded = (SC_MacroToken **)sc_arena_alloc_zero(
            &ex->scratch, bytes, _Alignof(SC_MacroToken *));
        if (inv->expanded == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        if (!sc_checked_mul((size_t)macro->param_count, sizeof(uint32_t),
                            &bytes)) {
            return SC_OUT_OF_MEMORY;
        }
        inv->expanded_counts = (uint32_t *)sc_arena_alloc_zero(
            &ex->scratch, bytes, _Alignof(uint32_t));
        if (inv->expanded_counts == NULL) {
            return SC_OUT_OF_MEMORY;
        }
    }

    status = sc_macro_frame_collect_args(ex, frame, macro, inv);
    if (status != SC_OK) {
        return status;
    }

    if (macro->param_count == 0u) {
        return sc_macro_arg_frame_done(ex, inv, 0u, NULL, 0u);
    }
    return sc_macro_frame_push(ex, inv->raw + inv->spans[0].start,
                               inv->spans[0].count, 0u,
                               SC_MACRO_FRAME_ARG, inv, 0u, NULL, 0u);
}

/*
 * Handles one token pulled from a frame span (BODY or ARG): looks
 * for macro expansion, blue paint suppression, and capture into
 * the ARG buffer. Returns SC_OK with *delivered true when out was
 * filled; *delivered false when the token was consumed by pushing
 * frames (the caller continues the loop).
 */
static SC_Status sc_macro_step_frame_token(SC_MacroExpanderImpl *ex,
                                           const SC_MacroToken *owned,
                                           uint16_t flags,
                                           bool *delivered,
                                           SC_Token *out)
{
    *delivered = false;

    /* Placemarker: never emitted, never captured. */
    if ((flags & SC_MACRO_FLAG_PLACEMARKER) != 0u) {
        return SC_OK;
    }

    /* Macro name identifier: expand unless blue. */
    if (owned->kind == (uint16_t)SC_TOKEN_IDENTIFIER &&
        owned->value != 0u) {
        const SC_MacroRecord *macro =
            sc_macro_lookup(NULL, (uint32_t)owned->value);
        if (macro != NULL && !sc_macro_is_blue(ex, (uint32_t)owned->value)) {
            if (!macro->function_like) {
                return sc_macro_frame_push(
                    ex, macro->body,
                    macro->body_count > (size_t)UINT32_MAX
                        ? UINT32_MAX
                        : (uint32_t)macro->body_count,
                    macro->name_id, SC_MACRO_FRAME_BODY, NULL, 0u, NULL,
                    0u);
            }
            /*
             * Function like from a frame: the '(' must be the next
             * token of THIS frame span (C23 6.10.5.1: the '(' comes
             * from the tokens following the name in the same
             * replacement context). Collect the arguments from the
             * frame stream and pre-expand them; when the '(' is not
             * there the name passes through (not an invocation).
             */
            {
                SC_MacroFrame *cur = &ex->stack[ex->stack_count - 1u];
                if (cur->cursor < cur->count &&
                    cur->tokens[cur->cursor].kind ==
                        (uint16_t)SC_TOKEN_LPAREN) {
                    return sc_macro_frame_begin_invoke(ex, cur, macro);
                }
                *delivered = true;
                sc_macro_emit_owned(owned, out);
                return SC_OK;
            }
        }
        /* Blue or absent macro: falls through to plain delivery. */
    }

    /*
     * Capture: while ANY ARG frame is live on the stack, every
     * token produced by the frames above it belongs to that
     * argument's pre expansion. Find the innermost (topmost) ARG
     * frame; when none exists the token is real output.
     */
    {
        size_t level = ex->stack_count;
        while (level != 0u) {
            SC_MacroFrame *scan = &ex->stack[level - 1u];
            if (scan->kind == SC_MACRO_FRAME_ARG) {
                SC_Status status = sc_macro_buf_append(ex, scan, owned);
                if (status != SC_OK) {
                    return status;
                }
                return SC_OK;
            }
            --level;
        }
    }

    *delivered = true;
    sc_macro_emit_owned(owned, out);
    return SC_OK;
}

SC_Status sc_macro_expand_next(SC_MacroExpander *expander, SC_Token *out)
{
    SC_MacroExpanderImpl *ex = &sc_macro_expander_instance;

    if (expander == NULL || out == NULL || !ex->live) {
        return SC_INVALID_ARGUMENT;
    }
    if (ex->fatal != SC_OK) {
        return ex->fatal; /* sticky resource failure */
    }

    for (;;) {
        /* 1. Drain frames. */
        while (ex->stack_count != 0u) {
            SC_MacroFrame *frame = &ex->stack[ex->stack_count - 1u];

            if (frame->cursor >= frame->count) {
                /* Frame drained. */
                if (frame->kind == SC_MACRO_FRAME_ARG) {
                    /* Copy the capture data out, pop THIS frame,
                     * then let the done handler push the next one:
                     * the handler must not see the drained ARG
                     * frame as the stack top it writes after. */
                    SC_Invocation *done_inv = frame->inv;
                    uint32_t done_arg = frame->arg_index;
                    SC_MacroToken *done_buf = frame->buf;
                    uint32_t done_count = frame->buf_count;
                    SC_Status status;
                    ex->stack_count--;
                    status = sc_macro_arg_frame_done(ex, done_inv,
                                                     done_arg, done_buf,
                                                     done_count);
                    if (status != SC_OK) {
                        if (status == SC_ERROR) {
                            sc_macro_abort_invoke(ex, done_inv);
                            sc_arena_reset(&ex->scratch);
                            ex->stack = NULL;
                            ex->stack_capacity = 0u;
                            out->kind = SC_TOKEN_ERROR;
                            out->flags = SC_TOKEN_FLAG_NONE;
                            out->value = 0u;
                            out->offset = 0u;
                            out->length = 0u;
                            out->file_id = 0u;
                            return SC_ERROR;
                        }
                        ex->fatal = status;
                        return status;
                    }
                    continue;
                }
                sc_macro_frame_pop(ex);
                continue;
            }

            {
                const SC_MacroToken *owned =
                    &frame->tokens[frame->cursor];
                uint16_t flags = owned->flags;
                bool delivered = false;
                SC_Status status;
                frame->cursor++;
                status = sc_macro_step_frame_token(ex, owned, flags,
                                                   &delivered, out);
                if (status != SC_OK) {
                    if (status == SC_ERROR) {
                        out->kind = SC_TOKEN_ERROR;
                        out->flags = SC_TOKEN_FLAG_NONE;
                        out->value = 0u;
                        out->offset = 0u;
                        out->length = 0u;
                        out->file_id = 0u;
                        return SC_ERROR;
                    }
                    ex->fatal = status;
                    return status;
                }
                if (delivered) {
                    return SC_OK;
                }
                /* else: token consumed by a push or a capture; the
                 * loop continues with the new top frame. */
            }
        }

        /* 2. Stack empty: pull from the source. */
        {
            SC_Token tok;
            SC_Status status = sc_macro_source_pull(ex, &tok);
            if (status != SC_OK) {
                ex->fatal = status;
                return status;
            }
            if (tok.kind == SC_TOKEN_EOF) {
                ex->eof_seen = true;
                *out = tok;
                return SC_OK;
            }

            if (tok.kind == SC_TOKEN_IDENTIFIER) {
                uint32_t id = (uint32_t)tok.value;
                const SC_MacroRecord *macro;

                if (id == 0u) {
                    /* Core did not intern: intern through the
                     * spelling resolver so lookup works and the
                     * output carries the id (rule 9). */
                    SC_String spelling = ex->spell(ex->spell_user, &tok);
                    if (sc_interner_intern(sc_macro_table_instance.interner,
                                           spelling, &id) != SC_OK) {
                        *out = tok; /* pass through unexpanded */
                        return SC_OK;
                    }
                    tok.value = id;
                }
                macro = sc_macro_lookup(NULL, id);
                if (macro != NULL && !sc_macro_is_blue(ex, id)) {
                    if (!macro->function_like) {
                        status = sc_macro_frame_push(
                            ex, macro->body,
                            macro->body_count > (size_t)UINT32_MAX
                                ? UINT32_MAX
                                : (uint32_t)macro->body_count,
                            macro->name_id, SC_MACRO_FRAME_BODY, NULL, 0u,
                            NULL, 0u);
                        if (status != SC_OK) {
                            if (status == SC_ERROR) {
                                *out = tok;
                                return SC_OK; /* pass through */
                            }
                            ex->fatal = status;
                            return status;
                        }
                        continue; /* deliver from the new frame */
                    }
                    {
                        /* Function like: needs '(' as the very next
                         * source token (peek, do not consume). */
                        SC_Token peek;
                        status = sc_macro_source_peek(ex, &peek);
                        if (status != SC_OK) {
                            ex->fatal = status;
                            return status;
                        }
                        if (peek.kind != SC_TOKEN_LPAREN) {
                            *out = tok; /* not an invocation */
                            return SC_OK;
                        }
                        {
                            SC_ArenaMark mark =
                                sc_arena_mark(&ex->scratch);
                            status = sc_macro_begin_invoke(ex, macro);
                            if (status != SC_OK) {
                                /* Rewind the failed invocation. */
                                (void)sc_arena_rewind(&ex->scratch,
                                                      mark);
                                if (status == SC_ERROR) {
                                    out->kind = SC_TOKEN_ERROR;
                                    out->flags = SC_TOKEN_FLAG_NONE;
                                    out->value = 0u;
                                    out->offset = tok.offset;
                                    out->length = tok.length;
                                    out->file_id = tok.file_id;
                                    return SC_ERROR;
                                }
                                ex->fatal = status;
                                return status;
                            }
                        }
                        continue; /* deliver from the ARG frames */
                    }
                }
                /* Blue painted or not a macro: pass through with
                 * the interner id in value (rule 9). */
                *out = tok;
                return SC_OK;
            }

            /* Any other source token passes through unchanged. */
            *out = tok;
            return SC_OK;
        }
    }
}
