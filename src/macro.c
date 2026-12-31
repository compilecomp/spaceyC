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
 * ============ ARENA LIFETIME (design 4.4) =========================
 *
 * SC_MacroTable owns six arena roles, all translation unit
 * lifetime:
 *   - map_buckets_a / map_buckets_b: alternating bucket arenas of
 *     the wrapped scstd map (interner id -> record array index);
 *   - map_entries: the scstd map's entry storage;
 *   - records_arena: append only macro records, body and parameter
 *     arrays, and the body arrays built during defines;
 *   - spellings_arena: copy once storage for punctuator, literal,
 *     stringized, and pasted spellings;
 *   - spell_meta_arena: ONLY the block origin ledger array of the
 *     spelling stream (see the BLOCK ORIGIN LEDGERS section). It
 *     holds no other storage and is never rewound or reset: a
 *     failed define rewinds records_arena, and an origin can be
 *     appended while a define is still being built, so the ledger
 *     array cannot live in the rewound arena (design 4.3: rewind
 *     releases every allocation made after the mark).
 *
 * SC_MacroExpander owns THREE reset paired arenas:
 *   - scratch: argument token records, per invocation substituted
 *     bodies, and work stack frames (token STRUCTURE only; the
 *     argument spelling bytes live in spelling_arena);
 *   - spelling_arena: ONLY the scratch spellings of argument
 *     tokens (one anchor byte, then payloads at alignment 1, and
 *     nothing else, so the stream cursor tracks addresses
 *     exactly);
 *   - meta_arena: ONLY the block origin ledger array of the
 *     spelling_arena stream.
 * The discipline:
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
 * Paired resets: every path that resets or destroys the scratch
 * arena (sc_macro_frame_pop draining to an empty stack, the
 * argument error path in sc_macro_expand_next, expander destroy,
 * and the create while live release) resets spelling_arena and
 * meta_arena together with it, then re-anchors the spelling
 * stream and reseeds its ledger (sc_macro_scratch_reset). Resetting
 * one without the others would leave ledger entries naming storage
 * that no longer holds the spellings they describe; the pairing is
 * the whole fix of the block boundary defect class.
 *
 * Why existing storage cannot serve: argument tokens must live while
 * their substitution is rescanned but MUST die with the invocation.
 * The table arenas are translation unit lifetime; keeping per
 * invocation copies there would grow without bound across a
 * translation unit, which the streaming rule forbids (design 2.2).
 *
 * ============ BLOCK ORIGIN LEDGERS (review FIX 1) ====================
 *
 * scstd arenas map NEW NON ADJACENT blocks when the current fills
 * (design 4.3: "existing live allocations never move when a new
 * block is acquired"). A flat "anchor + cumulative byte offset"
 * address is therefore only valid inside the FIRST block; the first
 * block boundary (~4 KiB) silently resolves offsets into the wrong
 * storage. Both spelling streams (the table's and the expander's)
 * keep a block origin ledger instead: an entry {base, start_off}
 * states that stream position start_off lives at address base, and
 * a copy appends a new entry whenever it does NOT land at the
 * address predicted from the newest entry (the first allocation
 * served by a fresh block). Resolution walks the entries backwards
 * and takes the first entry with start_off <= offset. Frozen
 * contract preserved: spelling_off stays a byte offset into the
 * spelling stream, and every offset resolves to exactly the bytes
 * the flat scheme produced inside the first block.
 *
 * ============ KNOWN WAVE 2 RESTRICTIONS =============================
 *
 * Function like invocation across a replacement boundary (review
 * FIX 4): C23 6.10.5 requires the rescanned replacement sequence
 * to be examined together with the following SOURCE tokens, so a
 * function like macro name ending a replacement list must be
 * collected with a '(' that arrives from the source stream. Wave 2
 * cannot absorb that cross stream collection: the preprocessor
 * executes directives only at engine quiescence (its #if dance
 * destroys and recreates expanders), and a pending invocation
 * crossing a directive is undefined per C23 6.10.5, so the dance
 * would destroy live engine state. The engine therefore diagnoses
 * "function-like macro invocation across a replacement boundary
 * is not supported" once per delivered name and delivers the name
 * unexpanded. Conformant collection is planned for wave 3.
 *
 * ============ WORK STACK AND BLUE PAINT (design 3.6) ================
 *
 * Expansion is a work list of frames, not host recursion. A frame
 * is one token span being rescanned plus its substitution context.
 * The stack is an arena grown array: a chain of DISTINCT macros may
 * be arbitrarily long (design 3.6: work stack growable, not fixed
 * 64).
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
 *     frames rewind on pop. Spelling resolution is a backwards
 *     ledger walk bounded by the origin count (one entry per arena
 *     block of the spelling stream; blocks grow geometrically, so
 *     the walk stays short).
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
 * Spelling storage bounds (review objective W3C3): there is NO
 * byte ceiling on a single spelling anymore. The former
 * SC_MACRO_SPELLING_MAX (4096, inherited from the source manager's
 * path byte bound, which no longer governs macro storage) and the
 * two fixed stack windows it sized (the stringize build buffer and
 * the paste join buffer) are gone; spelling storage is arena
 * proportional. The remaining limits are structural and both
 * checked (ACS 20.6): the uint32 spelling stream offset space
 * (offsets are uint32 stream positions in both the table and the
 * expander scratch stream) and the uint32 token length field. Their
 * exhaustion is a resource failure, never a diagnostic: the scratch
 * stream guard reports SC_LIMIT_EXCEEDED, the table reserve reports
 * false and its callers map that to SC_OUT_OF_MEMORY.
 */

/*
 * Internal flag (no overlap with SC_TOKEN_FLAG_*): the token's
 * spelling bytes live in the EXPANDER scratch spelling arena
 * (argument pass through literals) instead of the table spelling
 * arena. The bit is stripped before any token reaches the output,
 * so the public protocol (offsets reference the table spelling
 * arena) always holds. Substitution copies such spellings into the
 * table arena once, when the token enters a body buffer.
 */
#define SC_MACRO_FLAG_SCRATCH_SPELLING ((uint16_t)1u << 14)

typedef struct {
    uint32_t start; /* first token index of the argument inside the
                       invocation's raw token array */
    uint32_t count; /* tokens in this argument; 0 allowed */
} SC_MacroArgSpan;

/* Pending function like invocation, scratch allocated above the
 * invocation mark. One record per invocation alive on the stack.
 * ARG frames reference it while pre expanding its arguments; the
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
    uint32_t args_done;          /* arguments fully pre expanded */
    size_t stack_base;           /* stack depth below the first ARG
                                    frame of this invocation; error
                                    cleanup pops down to it */
} SC_Invocation;

typedef enum {
    SC_MACRO_FRAME_BODY = 1, /* rescanning a substituted body; the
                                frame's macro is painted blue */
    SC_MACRO_FRAME_ARG   = 2 /* pre expanding one raw argument into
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
                                    pre expands */
    SC_MacroToken *buf;          /* ARG: capture buffer base */
    uint32_t buf_count;          /* ARG: tokens captured so far */
    uint32_t buf_capacity;       /* ARG: buffer capacity */
} SC_MacroFrame;

/*
 * Block origin ledger entry (review FIX 1; see the banner section).
 * base is the address of spelling stream position start_off (the
 * first byte the owning arena block ever received for the stream);
 * an offset resolves as base + (offset - start_off). Entries are
 * appended in strictly increasing start_off order, so the last
 * entry always matches the newest spellings.
 */
typedef struct {
    const char *base;
    uint32_t start_off;
} SC_MacroOrigin;

typedef struct SC_MacroTable {
    SC_Interner *interner;    /* borrowed; MUST outlive the table */
    SC_Map map;               /* interner id -> record array index */
    SC_Arena map_buckets_a;
    SC_Arena map_buckets_b;
    SC_Arena map_entries;
    SC_Arena records_arena;   /* records + bodies + param arrays */
    SC_Arena spellings_arena; /* owned non identifier spellings */
    SC_Arena spell_meta_arena; /* ONLY the block origin ledger array;
                                  never rewound (see banner) */
    SC_MacroRecord *records;  /* append only; the map stores array
                                 INDEXES so record array growth needs
                                 no re keying */
    size_t record_count;
    size_t record_capacity;
    size_t spellings_off;     /* bump cursor of the spelling stream:
                                  0 is the anchor byte; copies hand
                                  out their PRE copy cursor */
    const char *spellings_base; /* anchor byte of the spelling
                                   stream; stable while live */
    SC_MacroOrigin *spell_origins; /* block origin ledger, grown in
                                      spell_meta_arena by checked
                                      doubling */
    size_t spell_origin_count;
    size_t spell_origin_capacity;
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
    SC_Arena spelling_arena; /* ONLY the scratch spellings of
                                argument tokens: one anchor byte,
                                then payloads at alignment 1 and
                                nothing else, so the stream cursor
                                tracks addresses exactly */
    SC_Arena meta_arena; /* ONLY the scratch spelling origin ledger
                            array; reset paired with the arenas
                            above (see banner) */
    const char *spelling_base; /* anchor byte of the scratch
                                 spelling stream; SCRATCH_SPELLING
                                 offsets are stream positions and
                                 resolve through the ledger */
    size_t spelling_off;   /* scratch spelling stream cursor: 0 is
                              the anchor byte; copies hand out
                              their PRE copy cursor */
    SC_MacroOrigin *spelling_origins; /* block origin ledger, grown
                                         in meta_arena by checked
                                         doubling */
    size_t spelling_origin_count;
    size_t spelling_origin_capacity;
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

/*
 * Appends one block origin to the table ledger, growing the array
 * by checked doubling (the local growth code follows the style of
 * the other growing arena arrays in this file; old arrays become
 * spell_meta_arena debris until table destroy). Returns false only
 * on resource limits.
 */
static bool sc_macro_table_origin_push(SC_MacroTableImpl *mt,
                                        const char *base, uint32_t start_off)
{
    if (mt->spell_origin_count == mt->spell_origin_capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_MacroOrigin *new_origins;
        if (mt->spell_origin_capacity > (SIZE_MAX >> 1u)) {
            return false;
        }
        new_capacity = mt->spell_origin_capacity == 0u
                           ? (size_t)4u
                           : mt->spell_origin_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_MacroOrigin),
                            &new_bytes)) {
            return false;
        }
        new_origins = (SC_MacroOrigin *)sc_arena_alloc(
            &mt->spell_meta_arena, new_bytes, _Alignof(SC_MacroOrigin));
        if (new_origins == NULL) {
            return false;
        }
        if (mt->spell_origin_count != 0u) {
            sc_memcpy(new_origins, mt->spell_origins,
                      mt->spell_origin_count * sizeof(SC_MacroOrigin));
        }
        mt->spell_origins = new_origins;
        mt->spell_origin_capacity = new_capacity;
    }
    mt->spell_origins[mt->spell_origin_count].base = base;
    mt->spell_origins[mt->spell_origin_count].start_off = start_off;
    mt->spell_origin_count++;
    return true;
}

/*
 * Resolves one table spelling stream offset to its byte address
 * through the block origin ledger. Walks the entries BACKWARDS and
 * takes the first entry with start_off <= offset.
 *
 * Loop invariant (review FIX 1): entries are strictly increasing
 * in start_off and the first entry starts at the anchor (stream
 * position 0), so the walk always terminates at a match; the loop
 * is bounded by spell_origin_count, and spell_origin_count grows
 * by one only when the stream crosses an arena block, so the walk
 * is short.
 *
 * Returns NULL only when the ledger is empty or the offset predates
 * the first entry: unreachable while the table is live (create
 * seeds the anchor entry).
 */
static const char *sc_macro_table_resolve(const SC_MacroTableImpl *mt,
                                           uint32_t offset)
{
    size_t i = mt->spell_origin_count;

    while (i != 0u) {
        const SC_MacroOrigin *origin = &mt->spell_origins[i - 1u];
        if (origin->start_off <= offset) {
            return origin->base + (offset - origin->start_off);
        }
        --i;
    }
    return NULL;
}

/*
 * Reserves length bytes at the tip of the table spelling stream and
 * reports the writable destination (bytes_out) plus the stream
 * offset of the reservation (offset_out: the PRE reservation cursor,
 * so offsets are stable stream positions). This is the ONE place
 * that owns the table stream's storage protocol: the uint32 offset
 * space guard, the predicted landing address check, and the block
 * origin ledger update (review FIX 1). sc_macro_table_copy_spelling
 * is reserve + sc_memcpy; sc_macro_stringize has no source buffer to
 * copy from, so it reserves once and fills the bytes with its two
 * pass exact size build. The ledger logic exists only here.
 *
 * There is no byte ceiling anymore (the former 4096 bound is gone,
 * W3C3): the limits are the uint32 offset space below and arena
 * failure. A zero length reservation fails because sc_arena_alloc
 * answers NULL + SC_OK for size zero (no storage consumed), which
 * is indistinguishable from failure here; no caller needs a zero
 * length table spelling.
 *
 * Failed reservation honesty: when the ledger append fails AFTER
 * the arena allocation succeeded, the allocated bytes stay as arena
 * debris, the stream cursor does NOT advance, and the next
 * reservation lands past the debris; the predicted address check
 * notices and opens a fresh ledger entry, so a failed reservation
 * never corrupts the resolvable prefix of the stream.
 */
static bool sc_macro_table_reserve_spelling(SC_MacroTableImpl *mt,
                                            size_t length,
                                            uint32_t *offset_out,
                                            char **bytes_out)
{
    const SC_MacroOrigin *last;
    char *bytes;

    /* Offset space guard (ACS 20.6: allocation arithmetic is
     * checked before storage is touched): the handed out offset and
     * the post reservation cursor must both stay inside the uint32
     * spelling stream. This is a genuine checked bound (offsets are
     * uint32 stream positions), not a byte ceiling on spellings. */
    if (mt->spellings_off > (size_t)UINT32_MAX ||
        length > (size_t)UINT32_MAX - mt->spellings_off) {
        return false;
    }
    if (mt->spell_origin_count == 0u) {
        return false; /* ledger missing: table not fully created */
    }
    /* Predicted landing address: spellings_arena holds only this
     * stream (anchor byte, then payloads at alignment 1), so while
     * the newest block keeps serving, addresses track the stream
     * cursor exactly. */
    last = &mt->spell_origins[mt->spell_origin_count - 1u];
    bytes = (char *)sc_arena_alloc(&mt->spellings_arena, length, 1u);
    if (bytes == NULL) {
        return false;
    }
    if (bytes != last->base + (mt->spellings_off - (size_t)last->start_off)) {
        /* Review FIX 1: the reservation did not land at the predicted
         * stream position, so a NEW (non adjacent) arena block
         * received it. Start a ledger entry so the flat stream
         * offset stays resolvable across the block boundary. */
        if (!sc_macro_table_origin_push(mt, bytes,
                                        (uint32_t)mt->spellings_off)) {
            return false;
        }
    }
    *offset_out = (uint32_t)mt->spellings_off;
    *bytes_out = bytes;
    mt->spellings_off += length;
    return true;
}

/*
 * Copies one spelling into the table's spelling arena: one reserve
 * plus one sc_memcpy. Storage is arena proportional; there is no
 * byte bound anymore, the limits are the uint32 offset space and
 * arena failure (sc_macro_table_reserve_spelling). Returns the
 * stream offset (the pre copy cursor); false on either limit.
 */
static bool sc_macro_table_copy_spelling(SC_MacroTableImpl *mt,
                                         SC_String spelling,
                                         uint32_t *offset_out)
{
    char *bytes;

    if (!sc_macro_table_reserve_spelling(mt, spelling.length, offset_out,
                                         &bytes)) {
        return false;
    }
    sc_memcpy(bytes, spelling.data, spelling.length);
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
        sc_arena_init(&mt->spellings_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&mt->spell_meta_arena, 0u, 0u) != SC_OK) {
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
    mt->spell_origins = NULL;
    mt->spell_origin_count = 0u;
    mt->spell_origin_capacity = 0u;
    mt->spellings_base = (const char *)sc_arena_alloc(&mt->spellings_arena,
                                                      1u, 1u);
    if (mt->spellings_base == NULL) {
        return NULL;
    }
    /* The 1 byte anchor pins the first block so spelling offsets are
     * stream positions into a stable base; spellings_off counts bytes
     * from the first ALLOCATED byte, so the anchor byte is stream
     * position 0 and never handed out. */
    mt->spellings_off = 1u;
    /* Seed the block origin ledger: the anchor byte IS stream
     * position 0, so the first entry covers every offset the
     * stream will hand out and the copy path's prediction is exact
     * from the first spelling on (review FIX 1). */
    if (!sc_macro_table_origin_push(mt, mt->spellings_base, 0u)) {
        return NULL;
    }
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
    sc_arena_destroy(&mt->spell_meta_arena);
    mt->records = NULL;
    mt->record_count = 0u;
    mt->record_capacity = 0u;
    mt->spellings_off = 0u;
    mt->spellings_base = NULL;
    mt->spell_origins = NULL;
    mt->spell_origin_count = 0u;
    mt->spell_origin_capacity = 0u;
    mt->interner = NULL;
    mt->live = false;
}

const SC_MacroRecord *sc_macro_lookup(const SC_MacroTable *table,
                                      uint32_t name_id)
{
    const SC_MacroTableImpl *mt = &sc_macro_table_instance;
    uint32_t record_index = 0u;

    (void)table; /* single instance: the handle is not the state */
    if (!mt->live || name_id == 0u) {
        return NULL;
    }
    /*
     * The map VALUE is the record index. sc_map_find's entry index
     * is a table position: after remove() and re insert() the
     * tombstone-reuse path re associates an old entry with a new
     * key, so the entry index no longer tracks the record array
     * (found by the wave 4 fuzz campaign: #undef then #define of
     * the same name served the dead record's body).
     */
    if (!sc_map_get(&mt->map, name_id, &record_index) ||
        (size_t)record_index >= mt->record_count) {
        return NULL; /* second check is defensive only: the map and
                        the array cannot disagree by construction */
    }
    return &mt->records[record_index];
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
 * everything else reads the table's spelling stream through the
 * block origin ledger (review FIX 1). The view is borrowed; callers
 * copy when the bytes must outlive the record's arenas (they never
 * need to: records live as long as the table).
 */
static SC_String sc_macro_owned_spelling(const SC_MacroTableImpl *mt,
                                         const SC_MacroToken *token)
{
    SC_String spelling;

    if (token->kind == (uint16_t)SC_TOKEN_IDENTIFIER) {
        return sc_interner_spelling(mt->interner, (uint32_t)token->value);
    }
    spelling.data = sc_macro_table_resolve(mt, token->spelling_off);
    if (spelling.data == NULL) {
        spelling.length = 0u; /* unreachable while the table is live */
        return spelling;
    }
    spelling.length = token->length;
    return spelling;
}

/*
 * True when a candidate definition is token identical to the stored
 * one per C23 6.10.5p2. Identifiers compare by interner ID; other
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
        /*
         * HAD_WS is stringize spelling metadata, not token identity:
         * C23 6.10.5p2 compares replacement lists as token
         * sequences and whitespace is transparent (review board
         * W4-R1 F3: `#define M 1+2` vs `#define M 1 + 2` are the
         * same definition; the raw flag compare rejected it).
         * DIGRAPH participates via the spelling bytes compared
         * below (a digraph is a different spelling).
         */
        if (a->kind != b->kind ||
            (a->flags & ~(uint16_t)SC_TOKEN_FLAG_HAD_WS) !=
                (b->flags & ~(uint16_t)SC_TOKEN_FLAG_HAD_WS) ||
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
            /* Body positions carry their whitespace context into the
             * stored record (stringize spelling of substituted
             * sequences; C23 6.10.5.1p4). */
            owned.flags = tok.flags &
                          (uint16_t)SC_TOKEN_FLAG_HAD_WS;
            owned.value = id;
            owned.spelling_off = 0u;
            owned.length =
                (uint32_t)sc_interner_spelling(mt->interner, id).length;
            owned.param_index = sc_macro_param_index(params, param_count, id);
        } else {
            uint32_t off = 0u;
            SC_String spelling = spell(spell_user, &tok);
            /* No byte bound anymore (W3C3): an arbitrarily long
             * literal (a 5000 byte string, say) stores like any
             * other; the only failure modes are the uint32 stream
             * offset space and arena exhaustion, both resource
             * failures, so the body rewind is followed by
             * SC_OUT_OF_MEMORY. */
            if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
                sc_arena_rewind(&mt->records_arena, body_mark);
                return SC_OUT_OF_MEMORY;
            }
            owned.kind = tok.kind;
            owned.flags = tok.flags &
                          (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                     SC_TOKEN_FLAG_PREFIXED |
                                     SC_TOKEN_FLAG_HAD_WS);
            owned.value = 0u;
            owned.spelling_off = off;
            /* The stored length is the length of the bytes actually
             * copied, not the raw source span: the spelling callback
             * hands out the DESPLICED logical spelling (C23 phase 2;
             * review board W3C3-R2 F1), and a spliced literal's raw
             * span (tok.length) is LONGER than its despliced bytes.
             * Recording the span length would promise bytes never
             * written and let sc_macro_table_view read past the
             * stored payload into the next spelling. The reserve
             * guard above already proved spelling.length fits the
             * uint32 length field. */
            owned.length = (uint32_t)spelling.length;
            owned.param_index = SC_MACRO_NO_PARAM;
        }
        body[body_count] = owned;
        ++body_count;
    }

    /* C23 6.10.5 constraint validation. */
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

    /* Redefinition rule (C23 6.10.5p2). The map VALUE is the
     * record index (see sc_macro_lookup: the entry index is a table
     * position, not a stable record id). */
    {
        uint32_t old_record = 0u;

        if (sc_map_get(&mt->map, name_id, &old_record)) {
            existing = old_record;
        } else {
            existing = SIZE_MAX;
        }
    }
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

/*
 * Appends one block origin to the scratch spelling ledger, growing
 * the array by checked doubling in meta_arena (old arrays become
 * meta_arena debris until the next paired reset). Returns false
 * only on resource limits.
 */
static bool sc_macro_expander_origin_push(SC_MacroExpanderImpl *ex,
                                           const char *base,
                                           uint32_t start_off)
{
    if (ex->spelling_origin_count == ex->spelling_origin_capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_MacroOrigin *new_origins;
        if (ex->spelling_origin_capacity > (SIZE_MAX >> 1u)) {
            return false;
        }
        new_capacity = ex->spelling_origin_capacity == 0u
                           ? (size_t)4u
                           : ex->spelling_origin_capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_MacroOrigin),
                            &new_bytes)) {
            return false;
        }
        new_origins = (SC_MacroOrigin *)sc_arena_alloc(
            &ex->meta_arena, new_bytes, _Alignof(SC_MacroOrigin));
        if (new_origins == NULL) {
            return false;
        }
        if (ex->spelling_origin_count != 0u) {
            sc_memcpy(new_origins, ex->spelling_origins,
                      ex->spelling_origin_count * sizeof(SC_MacroOrigin));
        }
        ex->spelling_origins = new_origins;
        ex->spelling_origin_capacity = new_capacity;
    }
    ex->spelling_origins[ex->spelling_origin_count].base = base;
    ex->spelling_origins[ex->spelling_origin_count].start_off = start_off;
    ex->spelling_origin_count++;
    return true;
}

/*
 * Resolves one scratch spelling stream offset to its byte address
 * through the scratch ledger. Same backwards walk, invariant, and
 * bound as sc_macro_table_resolve (the first entry starts at the
 * anchor, stream position 0, so the walk always matches while the
 * expander is live). Returns NULL only when the ledger is empty
 * (a reseed failure latched ex->fatal).
 */
static const char *sc_macro_scratch_resolve(
    const SC_MacroExpanderImpl *ex, uint32_t offset)
{
    size_t i = ex->spelling_origin_count;

    while (i != 0u) {
        const SC_MacroOrigin *origin = &ex->spelling_origins[i - 1u];
        if (origin->start_off <= offset) {
            return origin->base + (offset - origin->start_off);
        }
        --i;
    }
    return NULL;
}

/*
 * The PAIRED reset of all three expander arenas (review FIX 1:
 * missing one of them is the defect class this fix removes):
 * resets the work scratch arena, the scratch spelling arena, and
 * the spelling ledger arena together, clears the work stack and
 * the ledger, re-anchors the spelling stream (fresh 1 byte anchor
 * in spelling_arena, cursor back to 1), and reseeds the ledger with
 * the anchor entry. A reset keeps each arena's first block, so the
 * re-anchor and the seed are served from retained storage; if they
 * still fail, the expander cannot resolve any scratch spelling
 * afterwards, so the failure latches sticky in ex->fatal and the
 * next sc_macro_expand_next reports it.
 */
static void sc_macro_scratch_reset(SC_MacroExpanderImpl *ex)
{
    sc_arena_reset(&ex->scratch);
    sc_arena_reset(&ex->spelling_arena);
    sc_arena_reset(&ex->meta_arena);
    ex->stack = NULL;
    ex->stack_capacity = 0u;
    ex->spelling_off = 1u;
    ex->spelling_origins = NULL;
    ex->spelling_origin_count = 0u;
    ex->spelling_origin_capacity = 0u;
    ex->spelling_base = (const char *)sc_arena_alloc(&ex->spelling_arena,
                                                     1u, 1u);
    if (ex->spelling_base == NULL ||
        !sc_macro_expander_origin_push(ex, ex->spelling_base, 0u)) {
        ex->spelling_base = NULL;
        ex->spelling_origin_count = 0u;
        ex->fatal = SC_OUT_OF_MEMORY;
    }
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
 * pop empties the stack, the PAIRED reset below rewinds every
 * expander arena to the outermost invocation boundary (or the
 * arena start), which is the operation boundary rewind of the
 * arena lifetime discipline above.
 */
static void sc_macro_frame_pop(SC_MacroExpanderImpl *ex)
{
    SC_MacroFrame *top = &ex->stack[ex->stack_count - 1u];
    uint32_t blue_id = top->blue_id;

    ex->stack_count--;
    if (ex->stack_count == 0u) {
        sc_macro_scratch_reset(ex);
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
 * expander scratch spelling stream (through its block origin
 * ledger, review FIX 1); all others read the table stream through
 * the table ledger or the interner. The view is borrowed; callers
 * copy when keeping it.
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
        spelling.data = sc_macro_scratch_resolve(ex, token->spelling_off);
    } else {
        spelling.data = sc_macro_table_resolve(mt, token->spelling_off);
    }
    if (spelling.data == NULL) {
        spelling.length = 0u; /* unreachable while the engine is live */
        return spelling;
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
 * spelling arena (argument spellings live only for the invocation)
 * and is marked SCRATCH_SPELLING. Substitution copies scratch
 * spellings into the table arena once when a token enters a
 * substituted body that may outlive the invocation, so the arena
 * split stays sound.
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
        /* HAD_WS rides into the owned record: stringize spelling
         * (C23 6.10.5.1p4) depends on it (wave 4 fuzz fix). */
        out->flags = tok->flags & (uint16_t)SC_TOKEN_FLAG_HAD_WS;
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
        const SC_MacroOrigin *last;
        /*
         * A zero length spelling is a LEGAL token (the synthetic
         * ERROR token carries no bytes; found by the wave 4 rawbytes
         * campaign: an unterminated literal inside a macro argument
         * captured here, and the zero byte arena request — which
         * returns NULL by contract — was misread as exhaustion and
         * latched the sticky resource fatal, turning a diagnosed
         * compile error into exit 3). Store it as the empty spelling
         * instead of copying.
         */
        if (spelling.length == 0u) {
            out->kind = tok->kind;
            out->flags = (tok->flags &
                          (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                     SC_TOKEN_FLAG_PREFIXED |
                                     SC_TOKEN_FLAG_HAD_WS)) |
                         SC_MACRO_FLAG_SCRATCH_SPELLING;
            out->value = 0u;
            out->spelling_off = (uint32_t)ex->spelling_off;
            out->length = 0u;
            out->param_index = SC_MACRO_NO_PARAM;
            return SC_OK;
        }
        /* Offset space guard (ACS 20.6: allocation arithmetic is
         * checked before storage is touched): the handed out offset
         * and the post copy cursor must both stay inside the uint32
         * spelling stream. No byte bound anymore (W3C3): the scratch
         * spelling stream grows arena proportionally and this guard
         * is the genuine checked limit. */
        if (ex->spelling_off > (size_t)UINT32_MAX ||
            spelling.length > (size_t)UINT32_MAX - ex->spelling_off) {
            return SC_LIMIT_EXCEEDED;
        }
        if (ex->spelling_origin_count == 0u) {
            return SC_OUT_OF_MEMORY; /* ledger missing: a paired reset
                                        failed and latched fatal */
        }
        /* Predicted landing address: spelling_arena holds only this
         * stream (anchor byte, then payloads at alignment 1), so
         * while the newest block keeps serving, addresses track the
         * stream cursor exactly. */
        last = &ex->spelling_origins[ex->spelling_origin_count - 1u];
        copy = (char *)sc_arena_alloc(&ex->spelling_arena,
                                      spelling.length, 1u);
        if (copy == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        if (copy != last->base + (ex->spelling_off -
                                  (size_t)last->start_off)) {
            /* Review FIX 1: the copy did not land at the predicted
             * stream position, so a NEW (non adjacent) arena block
             * received it; start a ledger entry so the stream
             * offset stays resolvable across the block boundary. */
            if (!sc_macro_expander_origin_push(
                    ex, copy, (uint32_t)ex->spelling_off)) {
                return SC_OUT_OF_MEMORY;
            }
        }
        sc_memcpy(copy, spelling.data, spelling.length);
        out->kind = tok->kind;
        out->flags = (tok->flags &
                      (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                 SC_TOKEN_FLAG_PREFIXED |
                                 SC_TOKEN_FLAG_HAD_WS)) |
                     SC_MACRO_FLAG_SCRATCH_SPELLING;
        out->value = 0u;
        out->spelling_off = (uint32_t)ex->spelling_off;
        /* Copied byte count, not the raw source span: the spelling
         * view is the DESPLICED logical spelling (C23 phase 2), so a
         * spliced literal's span (tok->length) exceeds the bytes
         * actually stored; recording the span would make every
         * later view read past this payload (review board W3C3-R2
         * F1). The offset space guard above already proved the
         * copied length fits the uint32 field. */
        out->length = (uint32_t)spelling.length;
        out->param_index = SC_MACRO_NO_PARAM;
        ex->spelling_off += spelling.length;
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
 * frames to pre expand each argument per C23 6.10.5.1.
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
 * One raw argument token's contribution to a # stringize literal
 * (C23 6.10.5.2): a single leading space when a token already
 * contributed (wrote_any), then the spelling bytes with every " and
 * \ escaped. The SAME walker serves both stringize passes: dst ==
 * NULL only COUNTS the contribution into *cursor (sizing pass); dst
 * != NULL WRITES the bytes at *cursor and advances it (fill pass).
 * Routing both passes through one walker is stronger than the
 * counting/fill mirror discipline of sc_macro_substitute: the two
 * passes cannot drift because they are the same code. All size
 * arithmetic is checked: uint32 token lengths summed over a uint32
 * token count can in theory leave the size_t space, and an oversized
 * literal must fail as a resource limit, not miscount.
 */
static bool sc_macro_stringize_walk(SC_MacroExpanderImpl *ex,
                                    const SC_MacroToken *token,
                                    bool wrote_any, char *dst,
                                    size_t *cursor)
{
    SC_String spelling = sc_macro_owned_spelling_ex(ex, token);
    size_t pos = *cursor;
    size_t j;

    /*
     * C23 6.10.5.1p4 (wave 4 fuzz fix): a blank space separates two
     * argument tokens exactly when whitespace (or a comment) sat
     * between them in the source; no space is invented between
     * adjacent tokens. GCC and Clang spell "JOIN(7, 7)" from
     * `STR(JOIN(7, 7))`; the pre-fix engine spelled "JOIN ( 7 , 7 )
     * " and the -E differential flagged every such string.
     */
    if (wrote_any &&
        (token->flags & (uint16_t)SC_TOKEN_FLAG_HAD_WS) != 0u) {
        if (!sc_checked_add(pos, (size_t)1u, &pos)) {
            return false;
        }
        if (dst != NULL) {
            dst[pos - 1u] = ' ';
        }
    }
    for (j = 0u; j < spelling.length; ++j) {
        size_t width = (spelling.data[j] == '"' ||
                        spelling.data[j] == '\\')
                           ? (size_t)2u
                           : (size_t)1u;
        if (!sc_checked_add(pos, width, &pos)) {
            return false;
        }
        if (dst != NULL) {
            if (width == 2u) {
                dst[pos - 2u] = '\\';
            }
            dst[pos - 1u] = spelling.data[j];
        }
    }
    *cursor = pos;
    return true;
}

/*
 * Builds a stringize literal (C23 6.10.5.2) for the argument at
 * span index p. Spelling: leading/trailing argument whitespace is
 * already gone (the collector only kept tokens), internal
 * whitespace between argument tokens collapses to ONE space, and
 * every " and \ inside token spellings is escaped. The built bytes
 * (WITH enclosing quotes) are stored in the TABLE spelling arena:
 * a stringize result may feed a ## paste and the emitted token's
 * offset must reference stable storage (protocol section), so it
 * cannot live in the invocation scratch.
 *
 * Two pass exact size build (W3C3, replaces the former fixed 4096
 * byte stack buffer): the sizing pass counts the exact byte total
 * through sc_macro_stringize_walk, sc_macro_table_reserve_spelling
 * carves exactly that much out of the table spelling stream (also
 * proving the total fits the uint32 token length field), and the
 * fill pass writes the escaped bytes straight into the stream.
 * Storage is arena proportional; there is no byte ceiling.
 *
 * PREFIXED survives from the argument's first token when present.
 * Returns false only on resource limits (offset space, arena).
 */
static bool sc_macro_stringize(SC_MacroExpanderImpl *ex,
                               const SC_Invocation *inv, uint32_t p,
                               SC_MacroToken *out)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    const SC_MacroToken *raw_arg = inv->raw + inv->spans[p].start;
    uint32_t raw_count = inv->spans[p].count;
    uint32_t off = 0u;
    char *dst = NULL;
    size_t total = (size_t)1u; /* opening quote */
    size_t used = 0u;
    uint32_t i;
    bool wrote_any = false;

    /*
     * C23 6.10.5.2: the # operand is the parameter's argument
     * WITHOUT macro expansion (the raw argument prescan exception),
     * so the RAW series builds the string, not inv->expanded.
     */

    /* Sizing pass: the exact byte count, quotes included. */
    for (i = 0u; i < raw_count; ++i) {
        if (!sc_macro_stringize_walk(ex, &raw_arg[i], wrote_any, NULL,
                                     &total)) {
            return false;
        }
        wrote_any = true;
    }
    if (!sc_checked_add(total, (size_t)1u, &total)) {
        return false; /* closing quote */
    }

    /* Reserve the exact total in the TABLE spelling stream (the
     * result may feed ## and the emitted offset must reference
     * stable storage; see the banner). The reserve's uint32 offset
     * guard is what proves total fits out->length's uint32. */
    if (!sc_macro_table_reserve_spelling(mt, total, &off, &dst)) {
        return false;
    }

    /* Fill pass: the identical walk, now writing. used reaches total
     * exactly (same walker, same inputs, checked adds that pass 1
     * already proved fit); a false here is unreachable and would
     * only leave the reserved bytes as unwritten stream debris,
     * never a wrong offset or a short literal. out->length counts
     * both quotes; no terminator is stored (spellings are length
     * delimited). */
    dst[used] = '"';
    ++used;
    wrote_any = false;
    for (i = 0u; i < raw_count; ++i) {
        if (!sc_macro_stringize_walk(ex, &raw_arg[i], wrote_any, dst,
                                     &used)) {
            return false;
        }
        wrote_any = true;
    }
    dst[used] = '"';
    ++used; /* used == total by the single walker invariant */

    out->kind = (uint16_t)SC_TOKEN_STRING_CONST;
    out->flags = inv->spans[p].count != 0u
                     ? (inv->raw[inv->spans[p].start].flags &
                        (uint16_t)SC_TOKEN_FLAG_PREFIXED)
                     : SC_TOKEN_FLAG_NONE;
    out->value = 0u;
    out->spelling_off = off;
    out->length = (uint32_t)used;
    out->param_index = SC_MACRO_NO_PARAM;
    return true;
}

/*
 * Pastes two spellings (C23 6.10.5.3): join, relex through the
 * core callback, keep the joined spelling in the TABLE arena (the
 * emitted token needs a stable offset). Placemarker operands
 * (either side) yield the OTHER operand unchanged; two
 * placemarkers yield a placemarker. The relexed token kind and
 * flags come from the callback; the joined bytes are authoritative
 * for the stored spelling. When the callback reports a multi token
 * or invalid spelling the engine diagnoses the invalid paste.
 *
 * The join buffer is an exact size allocation from the EXPANDER
 * scratch arena (W3C3: the former fixed 4096 byte stack window is
 * gone; the frame now holds a few dozen bytes of locals and no
 * buffer); the join is consumed entirely during the call, so its
 * scratch lifetime is sound (see the allocation comment below).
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
        char *joined = NULL;
        size_t total;
        SC_String spelling;
        SC_Token relexed;
        uint32_t off = 0u;

        /* The join is bounded only by checked arithmetic and the
         * uint32 token length field (out->length must carry total).
         * An oversize join is a RESOURCE matter, not an invalid
         * paste: the operands were individually legal tokens, so
         * exhaustion reports SC_OUT_OF_MEMORY like every other
         * resource failure in this engine. The former 4096 byte
         * window (which misdiagnosed this as "invalid token") is
         * gone. */
        if (!sc_checked_add(ls.length, rs.length, &total) ||
            total > (size_t)UINT32_MAX) {
            return SC_OUT_OF_MEMORY;
        }
        if (total != 0u) {
            /* Exact size join buffer from the EXPANDER scratch arena
             * (field `scratch`: expansion work arena, rewound when
             * the invocation's frames drain). Frame lifetime is sound
             * because both consumers run DURING this call: the relex
             * callback (the frozen SC_RelexFn contract keeps the
             * joined spelling view valid for the duration of the
             * callback) and the table copy below, which moves the
             * bytes into stable storage. The emitted token references
             * the TABLE stream offset, never this buffer. */
            joined = (char *)sc_arena_alloc(&ex->scratch, total, 1u);
            if (joined == NULL) {
                return SC_OUT_OF_MEMORY;
            }
            sc_memcpy(joined, ls.data, ls.length);
            sc_memcpy(joined + ls.length, rs.data, rs.length);
        }
        /* total == 0 (both operands spell zero bytes; defensive
         * only, real tokens are never empty) keeps joined NULL: a
         * zero size arena allocation is a NULL + SC_OK no op that
         * must not be read as failure, and the SC_RelexFn contract
         * answers a zero length spelling as the invalid paste
         * signal below. */
        spelling.data = joined;
        spelling.length = total;

        if (ex->relex == NULL) {
            sc_macro_diag("pasting forms an invalid token");
            return SC_ERROR;
        }
        {
            SC_Status relex_status = ex->relex(ex->relex_user, spelling,
                                               &relexed);
            /* Resource failures from the callback are NOT invalid
             * pastes (review board W3C3-R2 F4): exhaustion is a
             * resource failure, never a diagnostic. Latch the sticky
             * engine fatal and propagate, exactly like every other
             * engine allocation site; only a genuine SC_ERROR (or a
             * relexed ERROR/EOF token) diagnoses the invalid paste.
             * The pp core's own fatal latch ends the unit as well. */
            if (relex_status == SC_OUT_OF_MEMORY ||
                relex_status == SC_LIMIT_EXCEEDED) {
                ex->fatal = relex_status;
                return relex_status;
            }
            if (relex_status != SC_OK || relexed.kind == SC_TOKEN_EOF ||
                relexed.kind == SC_TOKEN_ERROR) {
                sc_macro_diag("pasting forms an invalid token");
                return SC_ERROR;
            }
        }

        if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
            return SC_OUT_OF_MEMORY;
        }
        out->kind = relexed.kind;
        out->flags = (relexed.flags &
                      (uint16_t)(SC_TOKEN_FLAG_DIGRAPH |
                                 SC_TOKEN_FLAG_PREFIXED)) |
                     (uint16_t)(left->flags &
                                (uint16_t)SC_TOKEN_FLAG_HAD_WS);
        out->value = relexed.kind == (uint16_t)SC_TOKEN_IDENTIFIER
                         ? relexed.value
                         : 0u;
        out->spelling_off = off;
        out->length = (uint32_t)total;
        out->param_index = SC_MACRO_NO_PARAM;
        /* When the paste produces an identifier the interner id it
         * carries MUST be valid: the relexed callback token's value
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
        if (spelling.length == 0u) {
            /*
             * The zero length spelling is legal (the synthetic ERROR
             * token; review board W4-R1 F2, completing the rawbytes
             * fix): the table copy would ask the arena for zero
             * bytes, which returns NULL by contract and was misread
             * as exhaustion — latching the sticky resource fatal for
             * a diagnosed condition. Store the empty spelling at the
             * current stream position.
             */
            off = (uint32_t)mt->spellings_off;
        } else if (!sc_macro_table_copy_spelling(mt, spelling, &off)) {
            return false;
        }
    }
    token->spelling_off = off;
    token->flags &= (uint16_t)~SC_MACRO_FLAG_SCRATCH_SPELLING;
    return true;
}


/*
 * Substitutes one invocation whose arguments are fully
 * pre expanded (C23 6.10.5.3): one pass over the body, parameters
 * replaced by their expanded argument buffers, # stringizes its
 * parameter, ## merges neighbors with placemarker semantics for
 * empty operands. SCRATCH_SPELLING argument tokens entering the
 * result are copied ONCE into the table arena so the result frame
 * is independent of the invocation scratch lifetimes. The result
 * buffer is allocated in the scratch arena with the exact token
 * count from a counting pass, so its address is stable.
 *
 * ## operand shapes (review FIX 2 and FIX 3): the merge consumes
 * the LAST token of the preceding series and the FIRST token of
 * the following series (C23 6.10.5.3); the remaining tokens of a
 * multi token right argument follow the merged token. An empty
 * parameter series adjacent to ## contributes a placemarker, on
 * EITHER side: the left placemarker keeps result[result_count-1]
 * below valid (an empty left series used to read out of bounds).
 *
 * The counting pass and the fill pass are EXACT mirrors of each
 * other (same branches, same flag, same appends) and MUST stay in
 * lockstep; the counting pass exists only to size the result array
 * exactly. The four [P,##,Q] combinations (P, Q parameters with
 * expanded counts p and q):
 *
 *   p == 0, q == 0 : fill emits one placemarker        count 1
 *   p == 0, q > 0  : fill emits Q0..Q(q-1)             count q
 *                    (the placemarker merges with Q0)
 *   p > 0, q == 0  : fill emits P0..P(p-1)             count p
 *                    (the right placemarker merges in)
 *   p > 0, q > 0   : fill emits P0..P(p-2), the merged count p+q-1
 *                    P(p-1)+Q0, then Q1..Q(q-1)
 *
 * In every row the counting pass predicts exactly the fill output:
 * a parameter contributes its count; an empty parameter directly
 * before ## contributes one extra placemarker; a ## consumes the
 * right operand's first slot (count-1 more follow when count > 1).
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
    bool last_series_empty_param = false;

    /* Counting pass (mirror of the fill pass; see above). */
    {
        size_t need = 0u;
        bool count_last_empty_param = false;
        for (i = 0u; i < body_count; ++i) {
            if (body[i].kind == (uint16_t)SC_TOKEN_HASH) {
                ++i;
                ++need;
                count_last_empty_param = false;
            } else if (body[i].kind == (uint16_t)SC_TOKEN_HASHHASH) {
                ++i;
                /* i now indexes the ## right operand (never last:
                 * define validation). */
                if (count_last_empty_param || need == 0u) {
                    /* Left placemarker for an empty left parameter
                     * series (review FIX 2); the need == 0 term is
                     * the same defense as in the fill pass. */
                    ++need;
                }
                count_last_empty_param = false;
                if (body[i].param_index != SC_MACRO_NO_PARAM) {
                    /* C23 6.10.5.3: the ## right operand is the
                     * parameter's argument WITHOUT expansion, so
                     * the RAW series counts (review FIX 3: the first
                     * raw token merges into the left series' last
                     * slot; the rest follow). */
                    uint32_t raw_count =
                        inv->spans[body[i].param_index].count;
                    if (raw_count > 1u) {
                        need += (size_t)raw_count - 1u;
                    }
                }
            } else if (body[i].param_index != SC_MACRO_NO_PARAM) {
                /*
                 * C23 6.10.5.3: a parameter adjacent to ## (the left
                 * operand, or directly after one) contributes its RAW
                 * series; every other parameter position contributes
                 * the fully expanded argument.
                 */
                bool adjacent = i + 1u < body_count &&
                                body[i + 1u].kind ==
                                    (uint16_t)SC_TOKEN_HASHHASH;
                size_t p_count = adjacent
                    ? (size_t)inv->spans[body[i].param_index].count
                    : inv->expanded_counts[body[i].param_index];
                need += p_count;
                count_last_empty_param =
                    adjacent && p_count == 0u;
            } else {
                ++need;
                count_last_empty_param = false;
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
            /*
             * The stringized token occupies the `#` position in the
             * replacement list: its leading whitespace context is
             * the `#`'s (review board W4-R1 F16; GCC probe: with
             * `#define W(x) #x` and `#define D(x) W(y #x)`, `D(1)`
             * stringizes through W as "y \"1\"" — the space before
             * the # in D's body survives the chain).
             */
            stringized.flags =
                (uint16_t)((stringized.flags &
                            ~(uint16_t)SC_TOKEN_FLAG_HAD_WS) |
                           (body[i].flags &
                            (uint16_t)SC_TOKEN_FLAG_HAD_WS));
            result[result_count++] = stringized;
            ++i; /* consume the parameter token */
            last_series_empty_param = false;
            continue;
        }
        if (body[i].kind == (uint16_t)SC_TOKEN_HASHHASH) {
            /* Merge into the previous result token (## is never
             * first: define validation). Right operand below. */
            SC_MacroToken right;
            int32_t right_param = SC_MACRO_NO_PARAM;
            uint32_t right_count = 0u;
            SC_MacroToken merged;
            SC_Status paste_status;
            ++i;
            /* i now indexes the ## right operand (never last). */
            if (last_series_empty_param || result_count == 0u) {
                /* Review FIX 2: an empty LEFT parameter series
                 * contributes a placemarker FIRST, so
                 * result[result_count-1] below is always valid
                 * (mirrors the right side empty case). */
                result[result_count].kind = (uint16_t)SC_TOKEN_ERROR;
                result[result_count].flags = SC_MACRO_FLAG_PLACEMARKER;
                result[result_count].value = 0u;
                result[result_count].spelling_off = 0u;
                result[result_count].length = 0u;
                result[result_count].param_index = SC_MACRO_NO_PARAM;
                result_count++;
            }
            last_series_empty_param = false;
            if (body[i].param_index != SC_MACRO_NO_PARAM) {
                /* C23 6.10.5.3: the ## right operand is the
                 * argument WITHOUT macro expansion (raw series). */
                right_param = body[i].param_index;
                right_count = inv->spans[right_param].count;
                if (right_count == 0u) {
                    /* Empty argument: placemarker right operand. */
                    right.kind = (uint16_t)SC_TOKEN_ERROR;
                    right.flags = SC_MACRO_FLAG_PLACEMARKER;
                    right.value = 0u;
                    right.spelling_off = 0u;
                    right.length = 0u;
                    right.param_index = SC_MACRO_NO_PARAM;
                } else {
                    /* Review FIX 3: paste with the FIRST raw
                     * argument token; the remaining raw tokens
                     * follow the merged token below. */
                    right = inv->raw[inv->spans[right_param].start];
                }
            } else {
                right = body[i];
            }
            paste_status = sc_macro_paste(ex, &result[result_count - 1u],
                                          &right, &merged);
            if (paste_status != SC_OK) {
                return paste_status;
            }
            /* Promote the merged token: a placemarker shortcut in
             * sc_macro_paste copies an operand verbatim, and an
             * argument operand is SCRATCH spelled; the result frame
             * must never reference the invocation scratch (see
             * sc_macro_promote_copy). Table and interner backed
             * operands promote as no ops. */
            if (!sc_macro_promote_copy(ex, &merged)) {
                return SC_OUT_OF_MEMORY;
            }
            /* The paste may have produced a placemarker; keep
             * it in the buffer: the emit path strips them, and
             * a following ## still needs it as its left. */
            result[result_count - 1u] = merged;
            if (right_param != SC_MACRO_NO_PARAM && right_count > 1u) {
                uint32_t k;
                for (k = 1u; k < right_count; ++k) {
                    SC_MacroToken copy =
                        inv->raw[inv->spans[right_param].start + k];
                    if (!sc_macro_promote_copy(ex, &copy)) {
                        return SC_OUT_OF_MEMORY;
                    }
                    result[result_count++] = copy;
                }
            }
            continue;
        }
        if (body[i].param_index != SC_MACRO_NO_PARAM) {
            uint32_t p = (uint32_t)body[i].param_index;
            uint32_t k;
            /*
             * C23 6.10.5.3: a parameter that is the left operand of
             * ## contributes its RAW (unexpanded) argument series so
             * the merge pastes argument spellings, not expansions;
             * every other parameter position contributes the fully
             * expanded argument (argument prescan).
             */
            bool left_adjacent = i + 1u < body_count &&
                                 body[i + 1u].kind ==
                                     (uint16_t)SC_TOKEN_HASHHASH;
            if (left_adjacent) {
                uint32_t raw_count = inv->spans[p].count;
                for (k = 0u; k < raw_count; ++k) {
                    SC_MacroToken copy = inv->raw[inv->spans[p].start + k];
                    if (!sc_macro_promote_copy(ex, &copy)) {
                        return SC_OUT_OF_MEMORY;
                    }
                    if (k == 0u) {
                        /* The body position's whitespace context leads
                         * the substituted series (stringize spelling
                         * of the rescan input; C23 6.10.5.1p4). */
                        copy.flags =
                            (uint16_t)((copy.flags &
                                        ~(uint16_t)SC_TOKEN_FLAG_HAD_WS) |
                                       (body[i].flags &
                                        (uint16_t)SC_TOKEN_FLAG_HAD_WS));
                    }
                    result[result_count++] = copy;
                }
                last_series_empty_param = raw_count == 0u;
            } else {
                for (k = 0u; k < inv->expanded_counts[p]; ++k) {
                    SC_MacroToken copy = inv->expanded[p][k];
                    if (!sc_macro_promote_copy(ex, &copy)) {
                        return SC_OUT_OF_MEMORY;
                    }
                    if (k == 0u) {
                        /* Same body-context rule as the raw branch:
                         * the leading whitespace of the substituted
                         * series is the body position's (GCC spells
                         * "JOIN(7, 7)" from "JOIN(x, x)" with N->7;
                         * the expansion's own leading space from
                         * "#define N 7" must NOT surface). */
                        copy.flags =
                            (uint16_t)((copy.flags &
                                        ~(uint16_t)SC_TOKEN_FLAG_HAD_WS) |
                                       (body[i].flags &
                                        (uint16_t)SC_TOKEN_FLAG_HAD_WS));
                    }
                    result[result_count++] = copy;
                }
                last_series_empty_param = false;
            }
            continue;
        }
        {
            SC_MacroToken copy = body[i];
            if (!sc_macro_promote_copy(ex, &copy)) {
                return SC_OUT_OF_MEMORY;
            }
            result[result_count++] = copy;
            last_series_empty_param = false; /* mirror of the counting
                                                pass plain branch */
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

    if (sc_arena_init(&ex->scratch, 0u, 0u) != SC_OK ||
        sc_arena_init(&ex->spelling_arena, 0u, 0u) != SC_OK ||
        sc_arena_init(&ex->meta_arena, 0u, 0u) != SC_OK) {
        return NULL;
    }
    /* Anchor byte of the scratch spelling stream: pins the first
     * block and defines stream position 0 so SCRATCH_SPELLING
     * offsets never hand out 0. */
    ex->spelling_base = (const char *)sc_arena_alloc(&ex->spelling_arena,
                                                     1u, 1u);
    if (ex->spelling_base == NULL) {
        return NULL;
    }
    /* Seed the block origin ledger (review FIX 1): the anchor byte
     * IS stream position 0, so the first entry covers every offset
     * the stream will hand out and the copy path's prediction is
     * exact from the first spelling on. */
    if (!sc_macro_expander_origin_push(ex, ex->spelling_base, 0u)) {
        return NULL;
    }
    ex->spelling_off = 1u;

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
    /* Destroy is the terminal PAIRED reset: all three arenas go
     * together (review FIX 1). */
    sc_arena_destroy(&ex->scratch);
    sc_arena_destroy(&ex->spelling_arena);
    sc_arena_destroy(&ex->meta_arena);
    ex->stack = NULL;
    ex->stack_count = 0u;
    ex->stack_capacity = 0u;
    ex->blue_count = 0u;
    ex->spelling_base = NULL;
    ex->spelling_off = 0u;
    ex->spelling_origins = NULL;
    ex->spelling_origin_count = 0u;
    ex->spelling_origin_capacity = 0u;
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
 * the first ARG frame to pre expand argument 0. When the last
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
         * mark (sc_macro_expand_next does it). Argument spellings
         * live in spelling_arena, which is not rewound here (only
         * the paired resets rewind it); the failed invocation's
         * spelling bytes become dead debris until the next paired
         * reset reclaims them. */
        return status;
    }

    /* Push ARG frame 0 (or straight to substitution for the empty
     * parameter list case, which collect_args already validated as
     * an argument count error). */
    if (macro->param_count == 0u) {
        /* No parameters: nothing to pre expand; substitute from an
         * empty argument set. Unreachable in practice (the count
         * check in collect_args rejects () against 0 params with
         * the C23 empty argument rule). */
        return sc_macro_arg_frame_done(ex, inv, 0u, NULL, 0u);
    }
    return sc_macro_frame_push(ex, inv->raw + inv->spans[0].start,
                               inv->spans[0].count, 0u,
                               SC_MACRO_FRAME_ARG, inv, 0u, NULL, 0u);
}

/*
 * Finishes pre expansion of argument arg_index and either pushes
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
 * INSIDE a frame span (argument pre expansion or rescan): the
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
 * Innermost (topmost) ARG frame on the stack, or NULL when no
 * argument pre expansion is live. The backwards walk is bounded by
 * stack_count (the work stack is the only ARG frame storage).
 */
static SC_MacroFrame *sc_macro_top_arg_frame(SC_MacroExpanderImpl *ex)
{
    size_t level = ex->stack_count;

    while (level != 0u) {
        SC_MacroFrame *scan = &ex->stack[level - 1u];
        if (scan->kind == SC_MACRO_FRAME_ARG) {
            return scan;
        }
        --level;
    }
    return NULL;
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
                /*
                 * Object-like bodies push raw: no parameters exist,
                 * so only ## processing can differ from the stored
                 * bytes. A body containing ## MUST substitute (C23
                 * 6.10.5.3 pastes in every replacement list; found
                 * by the wave 4 corpus verification: `#define G a ##
                 * b` emitted "a ## b" where GCC pastes "ab"). The
                 * substitute path reads inv only through
                 * param_index, which is SC_MACRO_NO_PARAM for every
                 * stored token here, so a zero-parameter invocation
                 * drives it. Bodies without ## keep the raw push
                 * (the common case; no per-use cost added).
                 */
                bool body_pastes = false;
                size_t bi;

                for (bi = 0u; bi < macro->body_count; ++bi) {
                    if (macro->body[bi].kind ==
                        (uint16_t)SC_TOKEN_HASHHASH) {
                        body_pastes = true;
                        break;
                    }
                }
                /* Loud, never silent (review board W3C3-R2 F5): a
                 * body whose token count exceeds the uint32 frame
                 * span field fails as a structural resource limit
                 * instead of being clamped to a prefix. Unreachable
                 * before arena exhaustion (each stored body token
                 * costs tens of bytes), but the clamp was a silent
                 * truncation pattern the codebase rejects. */
                if (macro->body_count > (size_t)UINT32_MAX) {
                    ex->fatal = SC_LIMIT_EXCEEDED;
                    return SC_LIMIT_EXCEEDED;
                }
                if (body_pastes) {
                    SC_Invocation object_inv;
                    SC_MacroToken *body = NULL;
                    uint32_t body_count = 0u;
                    SC_Status status;

                    object_inv.macro = macro;
                    object_inv.spans = NULL;
                    object_inv.raw = NULL;
                    object_inv.expanded = NULL;
                    object_inv.expanded_counts = NULL;
                    object_inv.arg_count = 0u;
                    object_inv.raw_count = 0u;
                    object_inv.args_done = 0u;
                    object_inv.stack_base = ex->stack_count;
                    status = sc_macro_substitute(ex, &object_inv, &body,
                                                 &body_count);
                    if (status != SC_OK) {
                        return status;
                    }
                    return sc_macro_frame_push(
                        ex, body, body_count, macro->name_id,
                        SC_MACRO_FRAME_BODY, NULL, 0u, NULL, 0u);
                }
                return sc_macro_frame_push(
                    ex, macro->body, (uint32_t)macro->body_count,
                    macro->name_id, SC_MACRO_FRAME_BODY, NULL, 0u, NULL,
                    0u);
            }
            /*
             * Function like from a frame: the '(' must be the next
             * token of THIS frame span (C23 6.10.5.1: the '(' comes
             * from the tokens following the name in the same
             * replacement context). Collect the arguments from the
             * frame stream and pre expand them.
             *
             * When the '(' is NOT the next token of the frame, C23
             * would examine the name together with the following
             * SOURCE tokens; wave 2 cannot absorb that cross stream
             * collection (KNOWN WAVE 2 RESTRICTIONS, banner; review
             * FIX 4). With no ARG frame live the name would be real
             * output, so the engine diagnoses the unsupported
             * boundary ONCE and delivers the name as today. With an
             * ARG frame live below, the name is argument content:
             * capture silently (fall through to the capture scan
             * below); the outer rescan decides later.
             */
            {
                SC_MacroFrame *cur = &ex->stack[ex->stack_count - 1u];
                if (cur->cursor < cur->count &&
                    cur->tokens[cur->cursor].kind ==
                        (uint16_t)SC_TOKEN_LPAREN) {
                    return sc_macro_frame_begin_invoke(ex, cur, macro);
                }
                if (sc_macro_top_arg_frame(ex) == NULL) {
                    sc_macro_diag("function-like macro invocation across a "
                                  "replacement boundary is not supported");
                    *delivered = true;
                    sc_macro_emit_owned(owned, out);
                    return SC_OK;
                }
                /* Silent capture; the flag stays false so the
                 * capture scan below appends the token. */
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
        SC_MacroFrame *capture = sc_macro_top_arg_frame(ex);
        if (capture != NULL) {
            SC_Status status = sc_macro_buf_append(ex, capture, owned);
            if (status != SC_OK) {
                return status;
            }
            return SC_OK;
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
                            /* Paired reset of all three expander
                             * arenas (review FIX 1): the failed
                             * invocation dies whole. */
                            sc_macro_scratch_reset(ex);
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
                     * output carries the id (macro.h PUSH/PULL
                     * PROTOCOL section). */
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
                        /*
                         * Object-like body: substitute when it
                         * contains ## (C23 6.10.5.3 pastes in every
                         * replacement list; the raw push emitted the
                         * unglued tokens — wave 4 corpus finding,
                         * same fix as the frame span push site).
                         */
                        bool body_pastes = false;
                        size_t bi;

                        for (bi = 0u; bi < macro->body_count; ++bi) {
                            if (macro->body[bi].kind ==
                                (uint16_t)SC_TOKEN_HASHHASH) {
                                body_pastes = true;
                                break;
                            }
                        }
                        /* Loud, never silent (review board W3C3-R2
                         * F5): see the matching guard at the frame
                         * span push site; the uint32 span field is a
                         * structural limit, not a clamp. */
                        if (macro->body_count > (size_t)UINT32_MAX) {
                            ex->fatal = SC_LIMIT_EXCEEDED;
                            status = SC_LIMIT_EXCEEDED;
                        } else if (body_pastes) {
                            SC_Invocation object_inv;
                            SC_MacroToken *body = NULL;
                            uint32_t body_count = 0u;

                            object_inv.macro = macro;
                            object_inv.spans = NULL;
                            object_inv.raw = NULL;
                            object_inv.expanded = NULL;
                            object_inv.expanded_counts = NULL;
                            object_inv.arg_count = 0u;
                            object_inv.raw_count = 0u;
                            object_inv.args_done = 0u;
                            object_inv.stack_base = ex->stack_count;
                            status = sc_macro_substitute(ex, &object_inv,
                                                         &body,
                                                         &body_count);
                            if (status == SC_OK) {
                                status = sc_macro_frame_push(
                                    ex, body, body_count,
                                    macro->name_id,
                                    SC_MACRO_FRAME_BODY, NULL, 0u,
                                    NULL, 0u);
                            }
                        } else {
                            status = sc_macro_frame_push(
                                ex, macro->body,
                                (uint32_t)macro->body_count,
                                macro->name_id, SC_MACRO_FRAME_BODY,
                                NULL, 0u, NULL, 0u);
                        }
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
                 * the interner id in value (macro.h PUSH/PULL
                 * PROTOCOL section). */
                *out = tok;
                return SC_OK;
            }

            /* Any other source token passes through unchanged. */
            *out = tok;
            return SC_OK;
        }
    }
}

/* ---- spelling arena views ------------------------------------------------ */

/*
 * Borrows the spelling bytes at [offset, offset + length) of the
 * table spelling stream (macro.h contract). The range is trusted per
 * the caller contract; the checks below are defensive only and yield
 * an empty view instead of an out of range read. Offset 0 is the
 * stream's anchor byte and is rejected explicitly (review R3-F2:
 * with length 0 it did NOT fail the bounds check, so the anchor
 * could be handed out as an empty view); every other offset
 * resolves through the block origin ledger (review FIX 1).
 */
SC_String sc_macro_table_view(const SC_MacroTable *table, uint32_t offset,
                              uint32_t length)
{
    SC_MacroTableImpl *mt = &sc_macro_table_instance;
    SC_String view;

    (void)table; /* single instance: the handle is not the state */
    view.data = NULL;
    view.length = 0u;
    if (!mt->live) {
        return view;
    }
    if (offset == 0u ||
        (uint64_t)offset + (uint64_t)length > (uint64_t)mt->spellings_off) {
        return view; /* anchor byte or outside the stream cursor */
    }
    view.data = sc_macro_table_resolve(mt, offset);
    if (view.data == NULL) {
        return view; /* unreachable while the table is live */
    }
    view.length = length;
    return view;
}
