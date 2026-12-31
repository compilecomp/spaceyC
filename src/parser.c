/*
 * Translation unit declaration parser (design sections 2.3, 3.6;
 * plan.md milestone M4; src/parser.h is the frozen contract).
 *
 * Parses external declarations from the fully preprocessed token
 * stream: declaration specifiers, init declarator lists, declarators
 * through src/declarator.h, static_assert declarations in their
 * basic literal form, and symbol binding through the M3 type and
 * symbol tables. There is no AST: every completed declaration is
 * reduced to symbol bindings and the scratch state is rewound
 * (design section 3.1).
 *
 * Nesting discipline (design 3.6): parameter declarators nest inside
 * parameter lists. The scan keeps its state in two explicit growable
 * stacks in the parser scratch arena (ScFrame below) plus the
 * declarator op stack's watermark protocol (src/declarator.h); no
 * input controlled nesting uses host language recursion. Frame
 * arrays grow with checked arithmetic that preserves the live
 * sequence on failure (SC_OVERFLOW or a scratch failure aborts the
 * parse with a controlled resource diagnostic).
 *
 * Lookahead: the parser keeps one current token and one lookahead
 * token. The single ambiguity needing lookahead is an unanchored
 * `(` in a declarator: grouping paren versus function suffix. The
 * token after the `(` decides (a `*`, `(`, or identifier means a
 * grouping paren; a type keyword starts a parameter list). The one
 * form this cannot resolve, an abstract function type declarator
 * such as `int (int)` in a parameter list, is diagnosed as
 * unsupported (use the explicit pointer form); the deviation is
 * recorded in plan.md.
 *
 * C23 conformance: every acceptance and rejection rule in this file
 * was cross checked against GCC 14.2 with -std=c23
 * -pedantic-errors probes during development (wave 4 record).
 *
 * Storage: static singleton state below, arena owned, create and
 * destroy only (codebase pattern documented in src/interner.c).
 */

#include "parser.h"

#include "declarator.h"
#include "interner.h"
#include "token.h"

#include "scstd/arena.h"
#include "scstd/diagnostic.h"

/* ------------------------------------------------------------------ */
/* Specifier bookkeeping                                              */
/* ------------------------------------------------------------------ */

/*
 * Storage class bits. At most one may be set (C23 6.7.1p3), except
 * that THREAD_LOCAL may accompany STATIC or EXTERN; the collector
 * counts them separately and validates. CONSTEXPR is a C23 storage
 * class specifier: it is recognized and diagnosed as unsupported
 * per the design 1.4 profile, as is THREAD_LOCAL.
 */
#define SC_SC_TYPEDEF     ((uint16_t)1u << 0)
#define SC_SC_EXTERN      ((uint16_t)1u << 1)
#define SC_SC_STATIC      ((uint16_t)1u << 2)
#define SC_SC_AUTO        ((uint16_t)1u << 3)
#define SC_SC_REGISTER    ((uint16_t)1u << 4)
#define SC_SC_THREAD_LOCAL ((uint16_t)1u << 5)
#define SC_SC_CONSTEXPR   ((uint16_t)1u << 6)

/* Type specifier occurrence counts (C23 6.7.3). */
typedef struct {
    uint8_t seen_void;
    uint8_t seen_char;
    uint8_t seen_short;
    uint8_t seen_int;
    uint8_t seen_long;      /* may legally reach 2 (long long) */
    uint8_t seen_float;
    uint8_t seen_double;
    uint8_t seen_signed;
    uint8_t seen_unsigned;
    uint8_t seen_bool;      /* bool and _Bool both count here */
    uint8_t seen_tag;       /* struct/union tag used */
    uint8_t seen_typedef;   /* typedef name used */
} ScTypeCounts;

/* Collected declaration specifiers for one declaration. */
typedef struct {
    uint16_t storage;       /* SC_SC_* bits */
    uint16_t qualifiers;    /* SC_TYPE_QUAL_* bits from specifiers */
    bool has_inline;
    bool has_noreturn;
    ScTypeCounts types;
    uint32_t base_type;     /* resolved type id (specifier set) */
    bool base_is_typedef;   /* base came from a typedef name */
    uint32_t typedef_name;  /* interned id of that typedef, or 0 */
    uint32_t tag_name;      /* interned tag id, or 0 */
} ScSpecifiers;

/* ------------------------------------------------------------------ */
/* Parse frames                                                       */
/* ------------------------------------------------------------------ */

typedef enum {
    SC_FRAME_TU = 0,    /* parsing one external declaration */
    SC_FRAME_DECL,      /* scanning one declarator's op sequence */
    SC_FRAME_PARAMS     /* parsing one parameter type list */
} ScFrameKind;

/*
 * One open paren group inside a declarator scan. `anchored` is set
 * when the group's direct declarator core (identifier or the closing
 * paren of an inner group) has been seen; before that a `(` opens a
 * nested group, after it a `(` starts a parameter list.
 */
typedef struct {
    bool anchored;
} ScGroup;

typedef struct {
    ScFrameKind kind;
    /*
     * SC_FRAME_TU: the declaration's collected specifiers and the
     * scratch arena mark rewound when the declaration completes.
     */
    ScSpecifiers spec;
    SC_ArenaMark scratch_mark;
    /*
     * SC_FRAME_DECL: the op range [mark_lo, stack count) of this
     * declarator, the base type the applier starts from, and its
     * open paren groups. `abstract_ok` allows a declarator with no
     * identifier (parameter type lists only); `is_param` marks the
     * declarator as a parameter's, which turns array and function
     * results into pointers (C23 6.7.7) and appends the type to the
     * owning parameter frame on completion instead of binding a
     * file scope symbol.
     */
    size_t mark_lo;
    uint32_t base_type;
    ScGroup *groups;
    size_t group_count;
    size_t group_cap;
    bool abstract_ok;
    bool is_param;
    /*
     * SC_FRAME_PARAMS: the parameter type ids accumulated for the
     * function suffix, and the frame index of the declarator scan
     * that owns this list. The array lives in parser scratch and is
     * borrowed by the FUNCTION op until the owning declarator's
     * apply, so it is only rewound when the whole TU declaration
     * completes (the TU frame's scratch mark).
     */
    uint32_t *params;
    size_t param_count;
    size_t param_cap;
    size_t owner_frame;
} ScFrame;

/* ------------------------------------------------------------------ */
/* Parser singleton state                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    bool live;
    SC_Preprocessor *pp;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Interner *interner;
    bool interner_resolved;
    SC_DeclStack *decl_stack;   /* borrowed or owned (below) */
    bool owns_decl_stack;       /* true when this parser created it */

    SC_Arena scratch;      /* frame stacks, group arrays, param ids */

    SC_Token cur;          /* current token */
    SC_Token look;         /* one token lookahead */
    bool look_valid;       /* look holds a pulled token */

    /* Explicit frame stack (design 3.6): frames[0] is the TU frame. */
    ScFrame *frames;
    size_t frame_count;
    size_t frame_cap;

    uint32_t error_count;
    uint32_t decl_count;
    uint32_t rejected_count;
    bool oom;
} ScParserState;

static ScParserState sc_parser_instance;

/* ------------------------------------------------------------------ */
/* Small string helpers (used by the diagnostics below)               */
/* ------------------------------------------------------------------ */

static size_t sc_parser_cstr_len(const char *s)
{
    size_t n = 0u;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static SC_String sc_parser_cstr(const char *s)
{
    SC_String view;

    view.data = s;
    view.length = sc_parser_cstr_len(s);
    return view;
}

/* ------------------------------------------------------------------ */
/* Diagnostics                                                        */
/* ------------------------------------------------------------------ */

/* Location of one token through the preprocessor's locator. */
static SC_SourceLocation sc_parser_location(const ScParserState *p,
                                            const SC_Token *at)
{
    SC_SourceLocation location;
    uint32_t line = 0u;
    uint32_t column = 0u;

    location.file_id = at->file_id;
    location.line = 0u;
    location.column = 0u;
    if (p->pp != NULL &&
        sc_pp_locate(p->pp, at->file_id, at->offset,
                     &line, &column) == SC_OK) {
        location.line = line;
        location.column = column;
    }
    return location;
}

/* Emits one error at a token; counts it in the parser instance. */
static void sc_parser_error_at(ScParserState *p, const SC_Token *at,
                               const char *message)
{
    sc_diag_emit(SC_DIAG_ERROR, sc_parser_location(p, at),
                 (SC_String){ .data = message,
                              .length = sc_parser_cstr_len(message) });
    p->error_count++;
}

/*
 * Emits one "unsupported until a later milestone" error and counts
 * it as a rejected declaration contribution. These are honest
 * diagnoses of recognized-but-unimplemented constructs (design 1.4);
 * each message names the milestone that will implement the form.
 */
static void sc_parser_unsupported_at(ScParserState *p, const SC_Token *at,
                                     const char *message)
{
    sc_parser_error_at(p, at, message);
    p->rejected_count++;
}

/* Emits one error with a location borrowed from another token. */
static void sc_parser_error_loc(ScParserState *p, SC_SourceLocation location,
                                const char *message)
{
    sc_diag_emit(SC_DIAG_ERROR, location,
                 (SC_String){ .data = message,
                              .length = sc_parser_cstr_len(message) });
    p->error_count++;
}

/* ------------------------------------------------------------------ */
/* Token plumbing                                                     */
/* ------------------------------------------------------------------ */

/*
 * Pulls the next preprocessed token into the current slot; the
 * lookahead slot is untouched (it stays invalid, holding no token).
 * Returns false on a resource failure, which sets the parser's oom
 * flag and stops the run.
 */
static bool sc_parser_pull(ScParserState *p)
{
    SC_Status status;

    p->cur.flags = 0u;
    p->cur.kind = SC_TOKEN_EOF;
    status = sc_pp_next(p->pp, &p->cur);
    if (status != SC_OK) {
        p->oom = true;
        return false;
    }
    return true;
}

/*
 * Ensures the lookahead slot holds the token after the current one.
 * Invariant: look_valid is true exactly when look is the token that
 * follows cur (peeked but not yet consumed).
 */
static bool sc_parser_peek(ScParserState *p)
{
    if (p->look_valid) {
        return true;
    }
    p->look.flags = 0u;
    p->look.kind = SC_TOKEN_EOF;
    if (sc_pp_next(p->pp, &p->look) != SC_OK) {
        p->oom = true;
        return false;
    }
    p->look_valid = true;
    return true;
}

/* Discards the lookahead (used after the peek decided). */
static void sc_parser_drop_look(ScParserState *p)
{
    p->look_valid = false;
}

/*
 * Advances one token: the current token is consumed; the lookahead
 * (when already pulled) becomes current, otherwise a new token is
 * pulled directly. The invariant above is preserved either way.
 */
static bool sc_parser_advance(ScParserState *p)
{
    if (p->look_valid) {
        p->cur = p->look;
        p->look_valid = false;
        return true;
    }
    return sc_parser_pull(p);
}

/* Spelling of the current token, borrowed until the next pull. */
static bool sc_parser_spelling(ScParserState *p, SC_String *out)
{
    if (sc_pp_spelling(p->pp, &p->cur, out) != SC_OK) {
        return false;
    }
    return true;
}

/* Resolves the preprocessor's interner (available once started). */
static void sc_parser_resolve_interner(ScParserState *p)
{
    if (p->interner_resolved) {
        return;
    }
    p->interner = sc_pp_interner(p->pp);
    p->interner_resolved = true;
}

/* ------------------------------------------------------------------ */
/* Integer and character literals (M4 basic constant forms)           */
/* ------------------------------------------------------------------ */

/*
 * Parsed value of an integer literal or character constant in the
 * M4 basic form (design 1.4: static_assert "required in basic
 * form"; array bounds likewise). Operator-bearing constant
 * expressions are diagnosed as unsupported until milestone M5.
 *
 * Multi character constants and prefixed string forms never reach
 * this path as valid values: a multi character constant is
 * implementation defined and is diagnosed as unsupported here
 * rather than approximated (the deviation is recorded in plan.md).
 */
typedef struct {
    bool ok;             /* parsed as a basic constant */
    bool unsupported;    /* recognized constant form beyond M4 */
    uint64_t value;
} ScLiteral;

/*
 * Parses one pp-number spelling as a C23 integer literal: decimal,
 * octal, hexadecimal (0x), or binary (0b) digits with ' separators
 * (C23 6.4.4.1), optional suffix combinations of u/U and l/L/ll/LL
 * in their legal orders. Accumulates in uint64 with overflow
 * detection; the caller applies the range limit it needs.
 */
static ScLiteral sc_parse_integer_literal(SC_String spelling)
{
    ScLiteral result;
    const char *s = spelling.data;
    size_t n = spelling.length;
    size_t i = 0u;
    int base = 10;
    bool overflow = false;
    bool last_digit = false;
    bool last_separator = false;

    result.ok = false;
    result.unsupported = false;
    result.value = 0u;

    if (n == 0u) {
        return result;
    }

    /* Base prefix. */
    if (s[0] == '0' && n > 1u &&
        (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        i = 2u;
        last_separator = true; /* no digit yet after the prefix */
    } else if (s[0] == '0' && n > 1u &&
               (s[1] == 'b' || s[1] == 'B')) {
        base = 2;
        i = 2u;
        last_separator = true;
    } else if (s[0] == '0' && n > 1u) {
        base = 8;
        i = 1u;
        last_separator = false;
        last_digit = true; /* the leading 0 counts as a digit */
    } else {
        i = 0u;
    }

    /* Digits with C23 digit separators: a separator is legal only
     * strictly between two digits of the same literal. */
    for (; i < n; ++i) {
        char c = s[i];
        int digit = -1;

        if (c == '\'' ) {
            if (!last_digit || last_separator) {
                return result; /* leading, doubled, or trailing ' */
            }
            last_separator = true;
            continue;
        }
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        }
        if (digit < 0 || digit >= base) {
            break; /* suffix starts here (or invalid, caught below) */
        }
        last_digit = true;
        last_separator = false;
        {
            uint64_t scaled = result.value * (uint64_t)base;
            uint64_t added = scaled + (uint64_t)digit;
            if ((scaled / (uint64_t)base != result.value) ||
                added < scaled) {
                overflow = true;
            }
            result.value = added;
        }
    }
    if (!last_digit || last_separator) {
        return result; /* no digits, or a trailing separator */
    }

    /*
     * Suffix (C23 6.4.4.1): either order of the u and the l/ll
     * groups is legal: u, l, ll, ul, lu, ull, llu (case preserved
     * within each group: ll or LL, never lL or Ll).
     */
    if (i < n) {
        bool has_u = false;
        bool has_l = false;

        if (s[i] == 'u' || s[i] == 'U') {
            has_u = true;
            ++i;
        }
        if (i < n && (s[i] == 'l' || s[i] == 'L')) {
            has_l = true;
            ++i;
            if (i < n && (s[i] == 'l' || s[i] == 'L')) {
                if (s[i] != s[i - 1]) {
                    return result; /* lL or Ll: invalid mixed case */
                }
                ++i; /* ll/LL */
            }
        }
        if (!has_u && i < n && (s[i] == 'u' || s[i] == 'U')) {
            has_u = true;
            ++i; /* the llu/lu order */
        }
        if (i < n) {
            return result; /* trailing junk (float suffix, etc.) */
        }
        (void)has_u;
        (void)has_l;
    }

    if (overflow) {
        result.unsupported = true; /* beyond the 64-bit basic form */
        return result;
    }
    result.ok = true;
    return result;
}

/*
 * Parses one character constant spelling (quotes included by the
 * preprocessor spelling service) into its numeric value. Simple
 * escapes and a single character are the M4 basic form; a multi
 * character constant is marked unsupported (implementation defined;
 * never approximated).
 */
static ScLiteral sc_parse_char_literal(SC_String spelling)
{
    ScLiteral result;
    const char *s = spelling.data;
    size_t n = spelling.length;
    size_t i = 1u; /* skip the opening quote */

    result.ok = false;
    result.unsupported = false;
    result.value = 0u;

    if (n < 3u || s[0] != '\'') {
        return result;
    }

    if (s[i] == '\\') {
        ++i;
        if (i >= n) {
            return result;
        }
        switch (s[i]) {
        case 'n': result.value = 10u; break;
        case 't': result.value = 9u; break;
        case 'r': result.value = 13u; break;
        case '0': result.value = 0u; break;
        case '\\': result.value = 92u; break;
        case '\'': result.value = 39u; break;
        case '"': result.value = 34u; break;
        case 'a': result.value = 7u; break;
        case 'b': result.value = 8u; break;
        case 'f': result.value = 12u; break;
        case 'v': result.value = 11u; break;
        default:
            /* Hex/octal/other escapes are beyond the basic form. */
            result.unsupported = true;
            return result;
        }
        ++i;
    } else {
        /* Raw byte; UTF-8 multi-byte characters are unsupported. */
        if ((unsigned char)s[i] >= 0x80u) {
            result.unsupported = true;
            return result;
        }
        result.value = (uint64_t)(unsigned char)s[i];
        ++i;
    }

    if (i + 1u != n || s[i] != '\'') {
        result.unsupported = true; /* multi character constant */
        return result;
    }
    result.ok = true;
    return result;
}

/* Evaluates the current token as an M4 basic constant. */
static ScLiteral sc_parser_constant(ScParserState *p)
{
    SC_String spelling;
    ScLiteral literal;

    literal.ok = false;
    literal.unsupported = false;
    literal.value = 0u;

    if (!sc_parser_spelling(p, &spelling)) {
        return literal;
    }
    if (p->cur.kind == SC_TOKEN_PP_NUMBER) {
        return sc_parse_integer_literal(spelling);
    }
    if (p->cur.kind == SC_TOKEN_CHAR_CONST) {
        return sc_parse_char_literal(spelling);
    }
    return literal;
}

/* ------------------------------------------------------------------ */
/* Scratch helpers                                                    */
/* ------------------------------------------------------------------ */

/*
 * All frame, group, and parameter arrays live in one scratch arena
 * per parser instance. Growth preserves live data: arenas only
 * append, and a failed growth returns false, which aborts the parse
 * with a resource diagnostic (state is never truncated).
 */
/* Checked size_t multiplication (ACS 20.6; the scstd/hash.c house
 * pattern — the growth sites below must not rely on address space
 * running out first, and the banner claims checked arithmetic). */
static bool sc_parser_checked_mul(size_t a, size_t b, size_t *out)
{
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

static bool sc_parser_grow_frames(ScParserState *p)
{
    size_t new_cap;
    ScFrame *grown;

    if (p->frame_count < p->frame_cap) {
        return true;
    }
    if (p->frame_cap > SIZE_MAX / 2u) {
        return false;
    }
    new_cap = p->frame_cap * 2u;
    if (new_cap == 0u) {
        new_cap = 8u;
    }
    {
        size_t bytes = 0u;

        if (!sc_parser_checked_mul(new_cap, sizeof(ScFrame),
                                   &bytes)) {
            return false;
        }
        grown = (ScFrame *)sc_arena_alloc(&p->scratch, bytes,
                                          _Alignof(ScFrame));
    }
    if (grown == NULL) {
        return false;
    }
    if (p->frame_count > 0u) {
        for (size_t i = 0u; i < p->frame_count; ++i) {
            grown[i] = p->frames[i];
        }
    }
    p->frames = grown;
    p->frame_cap = new_cap;
    return true;
}

/* Appends one zeroed frame; returns its index or fails. */
static bool sc_parser_push_frame(ScParserState *p, ScFrameKind kind,
                                 size_t *index_out)
{
    ScFrame *frame;

    if (!sc_parser_grow_frames(p)) {
        return false;
    }
    frame = &p->frames[p->frame_count];
    *frame = (ScFrame){0}; /* every field starts zeroed */
    frame->kind = kind;
    *index_out = p->frame_count;
    p->frame_count++;
    return true;
}

/*
 * Pops frames down to target_count, popping the prototype scope of
 * every parameter list frame removed on the way (each SC_FRAME_PARAMS
 * pushed one SC_SCOPE_PROTOTYPE scope). Every error path unwinds
 * through this helper so the symbol table scope stack is never left
 * with stray scopes.
 */
static void sc_parser_unwind_frames(ScParserState *p, size_t target_count)
{
    while (p->frame_count > target_count) {
        ScFrame *frame = &p->frames[p->frame_count - 1u];

        if (frame->kind == SC_FRAME_PARAMS) {
            (void)sc_symbol_scope_pop(p->symbols);
        }
        if (frame->kind == SC_FRAME_DECL) {
            /*
             * An abandoned declarator's op range is garbage (review
             * board W4-R1 F10): without this rewind every malformed
             * declarator's ops persisted below all later watermarks
             * for the rest of the translation unit (ACS 16.2:
             * storage retained after final use).
             */
            (void)sc_decl_stack_rewind(p->decl_stack, frame->mark_lo);
        }
        p->frame_count--;
    }
}

/* Grows one declarator frame's group array. */
static bool sc_parser_grow_groups(ScParserState *p, ScFrame *frame)
{
    size_t new_cap;
    ScGroup *grown;

    if (frame->group_count < frame->group_cap) {
        return true;
    }
    if (frame->group_cap > SIZE_MAX / 2u) {
        return false;
    }
    new_cap = frame->group_cap * 2u;
    if (new_cap == 0u) {
        new_cap = 4u;
    }
    {
        size_t bytes = 0u;

        if (!sc_parser_checked_mul(new_cap, sizeof(ScGroup),
                                   &bytes)) {
            return false;
        }
        grown = (ScGroup *)sc_arena_alloc(&p->scratch, bytes,
                                          _Alignof(ScGroup));
    }
    if (grown == NULL) {
        return false;
    }
    for (size_t i = 0u; i < frame->group_count; ++i) {
        grown[i] = frame->groups[i];
    }
    frame->groups = grown;
    frame->group_cap = new_cap;
    return true;
}

/* Grows one parameter frame's type id array. */
static bool sc_parser_grow_params(ScParserState *p, ScFrame *frame)
{
    size_t new_cap;
    uint32_t *grown;

    if (frame->param_count < frame->param_cap) {
        return true;
    }
    if (frame->param_cap > SIZE_MAX / 2u) {
        return false;
    }
    new_cap = frame->param_cap * 2u;
    if (new_cap == 0u) {
        new_cap = 4u;
    }
    {
        size_t bytes = 0u;

        if (!sc_parser_checked_mul(new_cap, sizeof(uint32_t),
                                   &bytes)) {
            return false;
        }
        grown = (uint32_t *)sc_arena_alloc(&p->scratch, bytes,
                                           _Alignof(uint32_t));
    }
    if (grown == NULL) {
        return false;
    }
    for (size_t i = 0u; i < frame->param_count; ++i) {
        grown[i] = frame->params[i];
    }
    frame->params = grown;
    frame->param_cap = new_cap;
    return true;
}

/*
 * Composes "<prefix><middle><suffix>" into one scratch arena string
 * for diagnostics that name an identifier (rewound by the caller).
 * middle may be an empty view. Returns an empty view on resource
 * failure; the caller then falls back to the prefix alone.
 */
static SC_String sc_parser_compose(ScParserState *p, const char *prefix,
                                   SC_String middle, const char *suffix)
{
    size_t prefix_len = sc_parser_cstr_len(prefix);
    size_t suffix_len = sc_parser_cstr_len(suffix);
    char *buffer;

    if (prefix_len > SIZE_MAX - middle.length ||
        prefix_len + middle.length > SIZE_MAX - suffix_len ||
        prefix_len + middle.length + suffix_len == SIZE_MAX) {
        return sc_parser_cstr(prefix);
    }
    buffer = (char *)sc_arena_alloc(&p->scratch,
                                    prefix_len + middle.length +
                                        suffix_len + 1u,
                                    1u);
    if (buffer == NULL) {
        p->oom = true;
        return sc_parser_cstr(prefix);
    }
    for (size_t i = 0u; i < prefix_len; ++i) {
        buffer[i] = prefix[i];
    }
    for (size_t i = 0u; i < middle.length; ++i) {
        buffer[prefix_len + i] = middle.data[i];
    }
    for (size_t i = 0u; i < suffix_len; ++i) {
        buffer[prefix_len + middle.length + i] = suffix[i];
    }
    /* NUL terminate: every consumer hands message.data to the
     * cstr-length diagnostic path (review board W4-R1 F1: the exact
     * allocation left strlen reading stale arena bytes past the
     * composed text). */
    buffer[prefix_len + middle.length + suffix_len] = '\0';
    return (SC_String){ .data = buffer,
                        .length = prefix_len + middle.length +
                                  suffix_len };
}

/* ------------------------------------------------------------------ */
/* Recovery skips                                                     */
/* ------------------------------------------------------------------ */

/*
 * Consumes tokens through the next ';' (inclusive) or to end of
 * input. Used after a diagnosed declaration-level error so the TU
 * loop resumes at the next declaration. Always terminates: EOF
 * stops the scan, and every iteration consumes one token.
 */
static void sc_parser_skip_to_semicolon(ScParserState *p)
{
    while (p->cur.kind != SC_TOKEN_EOF) {
        bool was_semicolon = (p->cur.kind == SC_TOKEN_SEMICOLON);

        if (!sc_parser_advance(p)) {
            return;
        }
        if (was_semicolon) {
            return;
        }
    }
}

/*
 * Skips one braced group. The current token must be '{'. Token
 * level counting is correct for balanced braces regardless of the
 * contents (macro expansion is already complete upstream).
 */
static void sc_parser_skip_braces(ScParserState *p)
{
    size_t depth = 0u; /* the current token is counted by the loop */

    if (p->cur.kind != SC_TOKEN_LBRACE) {
        return;
    }
    while (p->cur.kind != SC_TOKEN_EOF) {
        bool done = false;

        if (p->cur.kind == SC_TOKEN_LBRACE) {
            ++depth;
        } else if (p->cur.kind == SC_TOKEN_RBRACE) {
            --depth;
            done = (depth == 0u);
        }
        if (!sc_parser_advance(p)) {
            return;
        }
        if (done) {
            return;
        }
    }
}

/*
 * Skips to the closing ']' (inclusive). A ';' guard stops at a
 * statement boundary so a malformed bracket never eats a whole
 * translation unit.
 */
static void sc_parser_skip_bracket(ScParserState *p)
{
    while (p->cur.kind != SC_TOKEN_EOF) {
        bool done = (p->cur.kind == SC_TOKEN_RBRACKET);
        bool bail = (p->cur.kind == SC_TOKEN_SEMICOLON);

        if (!sc_parser_advance(p)) {
            return;
        }
        if (done || bail) {
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Specifier collection                                               */
/* ------------------------------------------------------------------ */

/* Outcome of one specifier collection pass. */
typedef enum {
    SC_SPEC_OK = 0,
    SC_SPEC_DONE_SKIP   /* diagnosed; the declaration was skipped */
} ScSpecOutcome;

/* Per storage class occurrence counts (duplicate detection). */
typedef struct {
    uint8_t count_typedef;
    uint8_t count_extern;
    uint8_t count_static;
    uint8_t count_auto;
    uint8_t count_register;
    uint8_t count_thread_local;
    uint8_t count_constexpr;
} ScStorageCounts;

/*
 * True when the token can begin declaration specifiers (a
 * declaration, not a static_assert, which the TU loop handles
 * first). Struct and union keywords are declaration starts; an
 * identifier is one only when it names a visible typedef, which the
 * collector itself decides (the caller uses this predicate only for
 * the "is this a declaration at all" question, where a non-typedef
 * identifier produces the no-type-specifier diagnostic).
 */
static bool sc_token_is_specifier_start(uint16_t kind)
{
    switch (kind) {
    case SC_TOKEN_KW_TYPEDEF:
    case SC_TOKEN_KW_EXTERN:
    case SC_TOKEN_KW_STATIC:
    case SC_TOKEN_KW_AUTO:
    case SC_TOKEN_KW_REGISTER:
    case SC_TOKEN_KW_THREAD_LOCAL:
    case SC_TOKEN_KW__THREAD_LOCAL:
    case SC_TOKEN_KW_CONSTEXPR:
    case SC_TOKEN_KW_CONST:
    case SC_TOKEN_KW_VOLATILE:
    case SC_TOKEN_KW_RESTRICT:
    case SC_TOKEN_KW__ATOMIC:
    case SC_TOKEN_KW_INLINE:
    case SC_TOKEN_KW__NORETURN:
    case SC_TOKEN_KW_VOID:
    case SC_TOKEN_KW_CHAR:
    case SC_TOKEN_KW_SHORT:
    case SC_TOKEN_KW_INT:
    case SC_TOKEN_KW_LONG:
    case SC_TOKEN_KW_FLOAT:
    case SC_TOKEN_KW_DOUBLE:
    case SC_TOKEN_KW_SIGNED:
    case SC_TOKEN_KW_UNSIGNED:
    case SC_TOKEN_KW_BOOL:
    case SC_TOKEN_KW__BOOL:
    case SC_TOKEN_KW_STRUCT:
    case SC_TOKEN_KW_UNION:
    case SC_TOKEN_KW_ENUM:
        return true;
    default:
        return false;
    }
}

/*
 * Interns (or looks up) the current identifier's spelling and binds
 * or reuses a struct or union tag. Sets the base type through
 * type_out. The caller must already have consumed the struct/union
 * keyword; the current token must be the tag identifier or '{'.
 *
 * Returns false only on a resource failure. Syntax and conformance
 * problems are diagnosed here; `*skip_out` requests the caller to
 * abandon the declaration.
 */
static bool sc_parser_tag_declaration(ScParserState *p, SC_TypeKind kind,
                                      uint32_t *type_out, bool *skip_out,
                                      uint32_t *tag_name_out)
{
    SC_String spelling;
    uint32_t name_id = 0u;
    uint32_t type_id = 0u;
    uint32_t index;
    SC_SymbolInsertStatus status;
    const SC_Symbol *existing;

    *skip_out = false;
    *tag_name_out = 0u;

    if (p->cur.kind == SC_TOKEN_IDENTIFIER) {
        if (!sc_parser_spelling(p, &spelling)) {
            sc_parser_error_at(p, &p->cur,
                               "cannot resolve the tag name spelling");
            *skip_out = true;
            return true;
        }
        name_id = sc_interner_lookup(p->interner, spelling);
        if (name_id != 0u) {
            index = sc_symbol_lookup(p->symbols, SC_NS_TAG, name_id);
            if (index != SC_SYMBOL_INDEX_NONE) {
                existing = sc_symbol_get(p->symbols, index);
                if (existing->kind == SC_SYMBOL_TAG) {
                    *type_out = existing->type_id;
                    *tag_name_out = name_id;
                    if (!sc_parser_advance(p)) {
                        return false;
                    }
                    return true;
                }
            }
        }
        /* A fresh tag: intern the spelling and bind the tag name. */
        if (sc_interner_intern(p->interner, spelling, &name_id) !=
            SC_OK) {
            p->oom = true;
            return false;
        }
        if (sc_type_tag(p->types, kind, &type_id) != SC_OK) {
            p->oom = true;
            return false;
        }
        if (sc_symbol_insert(p->symbols, SC_NS_TAG, name_id,
                             SC_SYMBOL_TAG, type_id, 0u, &status,
                             &index) != SC_OK) {
            p->oom = true;
            return false;
        }
        *type_out = type_id;
        *tag_name_out = name_id;
        if (!sc_parser_advance(p)) {
            return false;
        }
        return true;
    }

    /* Anonymous or bodied aggregate: member lists are M8 work. */
    if (p->cur.kind == SC_TOKEN_LBRACE) {
        sc_parser_unsupported_at(
            p, &p->cur,
            "struct, union, and enum member lists are unsupported "
            "until milestone M8");
        *skip_out = true;
        return true;
    }
    sc_parser_error_at(p, &p->cur,
                       "expected a tag name in a struct or union "
                       "specifier");
    *skip_out = true;
    return true;
}

/*
 * Collects and validates one declaration specifier sequence
 * (C23 6.7.1, 6.7.3, and the probe-verified GCC behavior). The
 * current token is consumed while it belongs to the specifiers.
 *
 * On SC_SPEC_DONE_SKIP every diagnostic was already emitted and the
 * caller must skip the rest of the declaration to the next ';'.
 * The resolved base type id (builtins, a tag record, or a typedef
 * name's type) is returned through spec->base_type with the
 * specifier qualifiers applied.
 */
/*
 * Parameter-declaration specifier collection (review board W4-R1):
 * C23 parameter declarations accept `register` and reject every
 * other storage class (GCC 14.2 probes: `int f(register int x);`
 * accepted; `auto`/`static`/`extern`/`typedef` rejected with
 * "storage class specified for parameter"). The shared file-scope
 * rules do not apply (auto/register are legal at block scope in
 * general, but a parameter is not a block declaration).
 */
static ScSpecOutcome sc_parser_collect_specifiers(ScParserState *p,
                                                  ScSpecifiers *spec,
                                                  bool in_parameters)
{
    ScStorageCounts storage_counts;
    bool unsupported = false;
    bool failed = false;

    storage_counts.count_typedef = 0u;
    storage_counts.count_extern = 0u;
    storage_counts.count_static = 0u;
    storage_counts.count_auto = 0u;
    storage_counts.count_register = 0u;
    storage_counts.count_thread_local = 0u;
    storage_counts.count_constexpr = 0u;

    spec->storage = 0u;
    spec->qualifiers = 0u;
    spec->has_inline = false;
    spec->has_noreturn = false;
    spec->types.seen_void = 0u;
    spec->types.seen_char = 0u;
    spec->types.seen_short = 0u;
    spec->types.seen_int = 0u;
    spec->types.seen_long = 0u;
    spec->types.seen_float = 0u;
    spec->types.seen_double = 0u;
    spec->types.seen_signed = 0u;
    spec->types.seen_unsigned = 0u;
    spec->types.seen_bool = 0u;
    spec->types.seen_tag = 0u;
    spec->types.seen_typedef = 0u;
    spec->base_type = 0u;
    spec->base_is_typedef = false;
    spec->typedef_name = 0u;
    spec->tag_name = 0u;

    while (!failed && !unsupported) {
        uint16_t kind = p->cur.kind;
        uint8_t *count_slot = NULL;
        uint16_t storage_bit = 0u;

        switch (kind) {
        case SC_TOKEN_KW_TYPEDEF:
            count_slot = &storage_counts.count_typedef;
            storage_bit = SC_SC_TYPEDEF;
            break;
        case SC_TOKEN_KW_EXTERN:
            count_slot = &storage_counts.count_extern;
            storage_bit = SC_SC_EXTERN;
            break;
        case SC_TOKEN_KW_STATIC:
            count_slot = &storage_counts.count_static;
            storage_bit = SC_SC_STATIC;
            break;
        case SC_TOKEN_KW_AUTO:
            count_slot = &storage_counts.count_auto;
            storage_bit = SC_SC_AUTO;
            break;
        case SC_TOKEN_KW_REGISTER:
            count_slot = &storage_counts.count_register;
            storage_bit = SC_SC_REGISTER;
            break;
        case SC_TOKEN_KW_THREAD_LOCAL:
        case SC_TOKEN_KW__THREAD_LOCAL:
            count_slot = &storage_counts.count_thread_local;
            storage_bit = SC_SC_THREAD_LOCAL;
            break;
        case SC_TOKEN_KW_CONSTEXPR:
            count_slot = &storage_counts.count_constexpr;
            storage_bit = SC_SC_CONSTEXPR;
            break;
        default:
            count_slot = NULL;
            break;
        }
        if (count_slot != NULL) {
            if (*count_slot >= 1u) {
                sc_parser_error_at(p, &p->cur,
                                   "duplicate storage class specifier");
                failed = true;
                break;
            }
            *count_slot = 1u;
            spec->storage |= storage_bit;
            if (!sc_parser_advance(p)) {
                return SC_SPEC_DONE_SKIP;
            }
            continue;
        }

        switch (kind) {
        case SC_TOKEN_KW_CONST:
            spec->qualifiers |= SC_TYPE_QUAL_CONST;
            break;
        case SC_TOKEN_KW_VOLATILE:
            spec->qualifiers |= SC_TYPE_QUAL_VOLATILE;
            break;
        case SC_TOKEN_KW_RESTRICT:
            spec->qualifiers |= SC_TYPE_QUAL_RESTRICT;
            break;
        case SC_TOKEN_KW__ATOMIC:
            sc_parser_unsupported_at(
                p, &p->cur,
                "_Atomic is unsupported: atomic types are diagnosed "
                "until a later milestone");
            unsupported = true;
            break;
        case SC_TOKEN_KW_INLINE:
            spec->has_inline = true;
            break;
        case SC_TOKEN_KW__NORETURN:
            spec->has_noreturn = true;
            break;
        case SC_TOKEN_KW_VOID:
            spec->types.seen_void++;
            break;
        case SC_TOKEN_KW_CHAR:
            spec->types.seen_char++;
            break;
        case SC_TOKEN_KW_SHORT:
            spec->types.seen_short++;
            break;
        case SC_TOKEN_KW_INT:
            spec->types.seen_int++;
            break;
        case SC_TOKEN_KW_LONG:
            spec->types.seen_long++;
            break;
        case SC_TOKEN_KW_FLOAT:
            spec->types.seen_float++;
            break;
        case SC_TOKEN_KW_DOUBLE:
            spec->types.seen_double++;
            break;
        case SC_TOKEN_KW_SIGNED:
            spec->types.seen_signed++;
            break;
        case SC_TOKEN_KW_UNSIGNED:
            spec->types.seen_unsigned++;
            break;
        case SC_TOKEN_KW_BOOL:
        case SC_TOKEN_KW__BOOL:
            spec->types.seen_bool++;
            break;
        case SC_TOKEN_KW_STRUCT:
        case SC_TOKEN_KW_UNION: {
            SC_TypeKind tag_kind = (kind == SC_TOKEN_KW_STRUCT)
                ? SC_TYPE_STRUCT
                : SC_TYPE_UNION;
            bool skip_tag = false;
            uint32_t tag_type = 0u;
            uint32_t tag_name = 0u;

            if (spec->types.seen_tag > 0u || spec->types.seen_typedef > 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "two or more data types in "
                                   "declaration specifiers");
                failed = true;
                break;
            }
            if (!sc_parser_advance(p)) {
                return SC_SPEC_DONE_SKIP;
            }
            if (!sc_parser_tag_declaration(p, tag_kind, &tag_type,
                                           &skip_tag, &tag_name)) {
                return SC_SPEC_DONE_SKIP;
            }
            spec->types.seen_tag = 1u;
            spec->base_type = tag_type;
            spec->tag_name = tag_name;
            if (skip_tag) {
                unsupported = true;
            }
            continue;
        }
        case SC_TOKEN_KW_ENUM:
            /* Both forms are outside M4: forward references to enum
             * types are forbidden by C23 (GCC: "ISO C forbids
             * forward references to enum types") and member lists
             * arrive with M8. The diagnosis covers both honestly. */
            sc_parser_error_at(p, &p->cur,
                               "enum specifiers are unsupported "
                               "until milestone M8: forward "
                               "references to enum types are "
                               "forbidden and member lists are "
                               "not implemented");
            unsupported = true;
            break;
        case SC_TOKEN_KW_TYPEOF:
        case SC_TOKEN_KW_TYPEOF_UNQUAL:
            sc_parser_unsupported_at(
                p, &p->cur,
                "typeof and typeof_unqual are unsupported until a "
                "later milestone");
            unsupported = true;
            break;
        case SC_TOKEN_KW_ALIGNAS:
        case SC_TOKEN_KW__ALIGNAS:
            sc_parser_unsupported_at(
                p, &p->cur,
                "alignas is unsupported until a later milestone");
            unsupported = true;
            break;
        case SC_TOKEN_KW__BITINT:
            sc_parser_unsupported_at(
                p, &p->cur,
                "_BitInt is an unsupported type in spaceyc0");
            unsupported = true;
            break;
        case SC_TOKEN_KW__DECIMAL32:
        case SC_TOKEN_KW__DECIMAL64:
        case SC_TOKEN_KW__DECIMAL128:
            sc_parser_unsupported_at(
                p, &p->cur,
                "decimal floating types are unsupported in spaceyc0");
            unsupported = true;
            break;
        case SC_TOKEN_KW__COMPLEX:
            sc_parser_unsupported_at(
                p, &p->cur,
                "complex types are unsupported in spaceyc0");
            unsupported = true;
            break;
        case SC_TOKEN_KW_NULLPTR:
            sc_parser_unsupported_at(
                p, &p->cur,
                "nullptr is an unsupported expression form in "
                "spaceyc0");
            unsupported = true;
            break;
        case SC_TOKEN_IDENTIFIER: {
            SC_String spelling;
            uint32_t name_id;
            uint32_t index;

            /* A typedef name is a type specifier; any other
             * identifier ends the specifiers and starts the
             * declarator. Lookup only: interning happens when the
             * declarator binds its name. */
            if (!sc_parser_spelling(p, &spelling)) {
                return SC_SPEC_DONE_SKIP;
            }
            name_id = sc_interner_lookup(p->interner, spelling);
            if (name_id == 0u) {
                goto specifiers_end;
            }
            index = sc_symbol_lookup(p->symbols, SC_NS_ORDINARY,
                                     name_id);
            if (index == SC_SYMBOL_INDEX_NONE) {
                goto specifiers_end;
            }
            if (sc_symbol_get(p->symbols, index)->kind !=
                SC_SYMBOL_TYPEDEF) {
                goto specifiers_end;
            }
            if (spec->types.seen_tag > 0u ||
                spec->types.seen_typedef > 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "two or more data types in "
                                   "declaration specifiers");
                failed = true;
                break;
            }
            {
                unsigned seen_builtin =
                    (unsigned)(spec->types.seen_void +
                               spec->types.seen_char +
                               spec->types.seen_short +
                               spec->types.seen_int +
                               spec->types.seen_long +
                               spec->types.seen_float +
                               spec->types.seen_double +
                               spec->types.seen_signed +
                               spec->types.seen_unsigned +
                               spec->types.seen_bool);
                if (seen_builtin > 0u) {
                    /* A type specifier is already present: the
                     * identifier is the declarator name, even when
                     * it also names a typedef (probed against GCC:
                     * `typedef int T; int T;` reports a kind
                     * conflict, not a second type specifier). */
                    goto specifiers_end;
                }
            }
            spec->types.seen_typedef = 1u;
            spec->base_type =
                sc_symbol_get(p->symbols, index)->type_id;
            spec->base_is_typedef = true;
            spec->typedef_name = name_id;
            break;
        }
        default:
            goto specifiers_end;
        }
        if (!sc_parser_advance(p)) {
            return SC_SPEC_DONE_SKIP;
        }
        continue;

specifiers_end:
        break;
    }

    if (unsupported) {
        return SC_SPEC_DONE_SKIP;
    }
    if (failed) {
        return SC_SPEC_DONE_SKIP;
    }

    /* Storage class validation (C23 6.7.1). */
    {
        unsigned major = 0u;

        if (storage_counts.count_typedef > 0u) {
            ++major;
        }
        if (storage_counts.count_extern > 0u) {
            ++major;
        }
        if (storage_counts.count_static > 0u) {
            ++major;
        }
        if (storage_counts.count_auto > 0u) {
            ++major;
        }
        if (storage_counts.count_register > 0u) {
            ++major;
        }
        if (storage_counts.count_constexpr > 0u) {
            /* constexpr is a storage class specifier in C23; it is
             * outside the spaceyc0 profile. With typedef GCC also
             * rejects the combination; either way it is diagnosed. */
            sc_parser_unsupported_at(
                p, &p->cur,
                "constexpr declarations are unsupported until a "
                "later milestone");
            return SC_SPEC_DONE_SKIP;
        }
        if (storage_counts.count_thread_local > 0u) {
            sc_parser_unsupported_at(
                p, &p->cur,
                "thread-local storage duration is unsupported until "
                "a later milestone");
            return SC_SPEC_DONE_SKIP;
        }
        if (major > 1u) {
            sc_parser_error_at(p, &p->cur,
                               "multiple storage classes in "
                               "declaration specifiers");
            return SC_SPEC_DONE_SKIP;
        }
        if (in_parameters) {
            /* GCC-probed parameter rule: register is legal; every
             * other storage class is rejected. */
            if (storage_counts.count_auto > 0u ||
                storage_counts.count_static > 0u ||
                storage_counts.count_extern > 0u ||
                storage_counts.count_typedef > 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "storage class specified for"
                                   " parameter");
                return SC_SPEC_DONE_SKIP;
            }
        } else {
            if (storage_counts.count_auto > 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "file-scope declaration specifies "
                                   "'auto'");
                return SC_SPEC_DONE_SKIP;
            }
            if (storage_counts.count_register > 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "file-scope declaration specifies "
                                   "'register'");
                return SC_SPEC_DONE_SKIP;
            }
        }
    }

    /* Type specifier combination validation and base resolution. */
    {
        ScTypeCounts *t = &spec->types;
        /* Occurrence total: how many type specifier keywords (or
         * tag/typedef sources) were consumed. A bool would truncate
         * this sum and void out every combination check. */
        unsigned any_builtin = (unsigned)(t->seen_void + t->seen_char +
                                          t->seen_short + t->seen_int +
                                          t->seen_long + t->seen_float +
                                          t->seen_double +
                                          t->seen_signed +
                                          t->seen_unsigned +
                                          t->seen_bool);
        bool sign = false;
        bool unsign = false;
        uint32_t base = 0u;

        /* Duplicate occurrences (long may double, nothing else). */
        if (t->seen_void > 1u || t->seen_char > 1u ||
            t->seen_short > 1u || t->seen_int > 1u ||
            t->seen_float > 1u || t->seen_double > 1u ||
            t->seen_bool > 1u) {
            sc_parser_error_at(p, &p->cur,
                               "duplicate type specifier in "
                               "declaration specifiers");
            return SC_SPEC_DONE_SKIP;
        }
        if (t->seen_signed > 1u || t->seen_unsigned > 1u) {
            sc_parser_error_at(p, &p->cur,
                               "duplicate type specifier in "
                               "declaration specifiers");
            return SC_SPEC_DONE_SKIP;
        }
        if (t->seen_long > 2u) {
            sc_parser_error_at(p, &p->cur,
                               "'long long long' is too long for "
                               "spaceyc0");
            return SC_SPEC_DONE_SKIP;
        }
        if (t->seen_tag > 0u || t->seen_typedef > 0u) {
            if (any_builtin > 0u || (t->seen_tag > 0u &&
                                     t->seen_typedef > 0u)) {
                sc_parser_error_at(p, &p->cur,
                                   "two or more data types in "
                                   "declaration specifiers");
                return SC_SPEC_DONE_SKIP;
            }
            base = spec->base_type; /* tag record or typedef type */
        } else if (any_builtin == 0u) {
            sc_parser_error_at(p, &p->cur,
                               "declaration requires at least one "
                               "type specifier");
            return SC_SPEC_DONE_SKIP;
        } else {
            sign = (t->seen_signed > 0u);
            unsign = (t->seen_unsigned > 0u);
            if (sign && unsign) {
                sc_parser_error_at(p, &p->cur,
                                   "both 'signed' and 'unsigned' in "
                                   "declaration specifiers");
                return SC_SPEC_DONE_SKIP;
            }

            if (t->seen_void > 0u) {
                if (any_builtin != (unsigned)t->seen_void) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                base = SC_TYPE_ID_VOID;
            } else if (t->seen_bool > 0u) {
                if (any_builtin != (unsigned)t->seen_bool) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                base = SC_TYPE_ID_BOOL;
            } else if (t->seen_char > 0u) {
                if (t->seen_short > 0u || t->seen_long > 0u ||
                    t->seen_int > 0u || t->seen_float > 0u ||
                    t->seen_double > 0u || t->seen_bool > 0u) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                if (sign) {
                    base = SC_TYPE_ID_SCHAR;
                } else if (unsign) {
                    base = SC_TYPE_ID_UCHAR;
                } else {
                    base = SC_TYPE_ID_CHAR; /* plain char is signed */
                }
            } else if (t->seen_float > 0u) {
                /*
                 * Sign specifiers are forbidden on floating types
                 * (review board W4-R1; GCC probes reject `signed
                 * float` and `unsigned float` with "both 'signed'
                 * and 'float' in declaration specifiers").
                 */
                if (sign || unsign) {
                    sc_parser_error_at(p, &p->cur,
                                       "both 'signed'/'unsigned' and"
                                       " 'float' in declaration"
                                       " specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                if (any_builtin != (unsigned)t->seen_float) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                base = SC_TYPE_ID_FLOAT;
            } else if (t->seen_double > 0u) {
                if (t->seen_long > 0u) {
                    sc_parser_unsupported_at(
                        p, &p->cur,
                        "long double is unsupported in spaceyc0");
                    return SC_SPEC_DONE_SKIP;
                }
                if (sign || unsign) {
                    sc_parser_error_at(p, &p->cur,
                                       "both 'signed'/'unsigned' and"
                                       " 'double' in declaration"
                                       " specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                if (any_builtin != (unsigned)t->seen_double) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                base = SC_TYPE_ID_DOUBLE;
            } else if (t->seen_short > 0u) {
                if (t->seen_long > 0u || t->seen_float > 0u ||
                    t->seen_double > 0u) {
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                if (unsign) {
                    base = SC_TYPE_ID_USHORT;
                } else {
                    base = SC_TYPE_ID_SHORT;
                }
            } else if (t->seen_long > 0u) {
                if (t->seen_float > 0u || t->seen_double > 0u) {
                    /* long double handled above; float+long is an
                     * invalid combination. */
                    sc_parser_error_at(p, &p->cur,
                                       "two or more data types in "
                                       "declaration specifiers");
                    return SC_SPEC_DONE_SKIP;
                }
                if (t->seen_long == 2u) {
                    if (unsign) {
                        base = SC_TYPE_ID_ULLONG;
                    } else {
                        base = SC_TYPE_ID_LLONG;
                    }
                } else {
                    if (unsign) {
                        base = SC_TYPE_ID_ULONG;
                    } else {
                        base = SC_TYPE_ID_LONG;
                    }
                }
            } else if (t->seen_int > 0u) {
                if (unsign) {
                    base = SC_TYPE_ID_UINT;
                } else {
                    base = SC_TYPE_ID_INT;
                }
            } else {
                /* signed, unsigned, or both handled above: alone
                 * they imply int. */
                if (unsign) {
                    base = SC_TYPE_ID_UINT;
                } else {
                    base = SC_TYPE_ID_INT;
                }
            }
        }

        /* Qualifier application on the base type. Qualified
         * function types are forbidden (GCC: "ISO C forbids
         * qualified function types"); restrict on a non pointer is
         * a constraint violation handled by the type table. */
        if (spec->qualifiers != 0u) {
            const SC_Type *record = sc_type_get(p->types, base);

            if (record != NULL && record->kind == SC_TYPE_FUNCTION) {
                sc_parser_error_at(p, &p->cur,
                                   "ISO C forbids qualified function "
                                   "types");
                return SC_SPEC_DONE_SKIP;
            }
            if (sc_type_qualified(p->types, base, spec->qualifiers,
                                  &base) != SC_OK) {
                sc_parser_error_at(p, &p->cur,
                                   "invalid qualifiers for this type "
                                   "(restrict requires a pointer)");
                return SC_SPEC_DONE_SKIP;
            }
        }
        spec->base_type = base;
    }
    return SC_SPEC_OK;
}

/* ------------------------------------------------------------------ */
/* Symbol binding                                                     */
/* ------------------------------------------------------------------ */

/*
 * Binds one declared name at file scope per the C23 rules probed
 * against GCC (6.2.2 linkage, 6.2.7 compatibility, 6.7 constraints).
 * All redeclaration outcomes are diagnosed here. Returns false only
 * on a resource failure.
 */
static bool sc_parser_bind_file_symbol(ScParserState *p,
                                       const ScSpecifiers *spec,
                                       uint32_t name_id, uint32_t type_id,
                                       const SC_Token *at)
{
    SC_SymbolKind kind;
    uint16_t flags = 0u;
    uint32_t index;
    SC_SymbolInsertStatus status;
    const SC_Type *record = sc_type_get(p->types, type_id);
    bool is_function = (record != NULL && record->kind == SC_TYPE_FUNCTION);

    if ((spec->storage & SC_SC_TYPEDEF) != 0u) {
        kind = SC_SYMBOL_TYPEDEF;
    } else if (is_function) {
        kind = SC_SYMBOL_FUNCTION;
    } else {
        kind = SC_SYMBOL_OBJECT;
    }

    if (kind == SC_SYMBOL_FUNCTION) {
        if ((spec->storage & SC_SC_STATIC) != 0u) {
            flags = SC_SYMBOL_FLAG_INTERNAL_LINKAGE;
        } else {
            flags = SC_SYMBOL_FLAG_EXTERNAL_LINKAGE;
        }
    } else if (kind == SC_SYMBOL_OBJECT) {
        if ((spec->storage & SC_SC_STATIC) != 0u) {
            flags = SC_SYMBOL_FLAG_INTERNAL_LINKAGE |
                    SC_SYMBOL_FLAG_STATIC_STORAGE |
                    SC_SYMBOL_FLAG_TENTATIVE;
        } else if ((spec->storage & SC_SC_EXTERN) != 0u) {
            flags = SC_SYMBOL_FLAG_EXTERNAL_LINKAGE;
        } else {
            flags = SC_SYMBOL_FLAG_EXTERNAL_LINKAGE |
                    SC_SYMBOL_FLAG_TENTATIVE;
        }
    }

    /* inline and _Noreturn are function specifiers only (probed). */
    if ((spec->has_inline || spec->has_noreturn) &&
        kind != SC_SYMBOL_FUNCTION) {
        sc_parser_error_at(p, at,
                           "inline and _Noreturn are function "
                           "specifiers and apply to function "
                           "declarations only");
        return true;
    }

    if (sc_symbol_insert(p->symbols, SC_NS_ORDINARY, name_id, kind,
                         type_id, flags, &status, &index) != SC_OK) {
        p->oom = true;
        return false;
    }
    if (status == SC_SYMBOL_SAME_SCOPE_EXISTS) {
        const SC_Symbol *existing = sc_symbol_get(p->symbols, index);
        SC_String name = sc_interner_spelling(p->interner, name_id);
        SC_String message;

        if (existing->kind != kind) {
            message = sc_parser_compose(p, "redeclared as different "
                                           "kind of symbol: '",
                                        name, "'");
            sc_parser_error_at(p, at, message.data != NULL
                ? (const char *)message.data
                : "redeclared as different kind of symbol");
            return true;
        }
        if (!sc_type_compatible(p->types, existing->type_id, type_id)) {
            message = sc_parser_compose(p, "conflicting types for '",
                                        name, "'");
            sc_parser_error_at(p, at, message.data != NULL
                ? (const char *)message.data
                : "conflicting types");
            return true;
        }

        /* Linkage rules (C23 6.2.2, probed). */
        if ((flags & SC_SYMBOL_FLAG_INTERNAL_LINKAGE) != 0u &&
            (existing->flags & SC_SYMBOL_FLAG_INTERNAL_LINKAGE) == 0u) {
            message = sc_parser_compose(
                p, "static declaration follows non-static "
                   "declaration: '", name, "'");
            sc_parser_error_at(p, at, message.data != NULL
                ? (const char *)message.data
                : "static declaration follows non-static "
                  "declaration");
            return true;
        }

        /* Merge: prefer the more complete type and accumulate the
         * tentative bit (int a[]; int a[3]; and the extern-after-
         * plain case). Updates go through sc_symbol_merge, the M4
         * symbol contract extension. */
        {
            uint16_t merged_flags =
                (uint16_t)(existing->flags | (flags &
                            SC_SYMBOL_FLAG_TENTATIVE));
            uint32_t merged_type = existing->type_id;
            const SC_Type *old_record;

            old_record = sc_type_get(p->types, existing->type_id);
            if (old_record != NULL &&
                old_record->kind == SC_TYPE_ARRAY) {
                /* Keep the existing incomplete array only while the
                 * new type is still incomplete. */
                const SC_Type *new_record;

                new_record = sc_type_get(p->types, type_id);
                if (new_record != NULL &&
                    sc_type_array_elements(p->types, type_id) !=
                        SC_TYPE_ARRAY_INCOMPLETE) {
                    merged_type = type_id;
                }
            } else {
                /* Same-compatible scalars/functions: keep the first
                 * id (they intern identically anyway). */
            }
            if (sc_symbol_merge(p->symbols, index, merged_type,
                                merged_flags) != SC_OK) {
                p->oom = true;
                return false;
            }
        }
    }
    return true;
}

/*
 * Binds one named parameter inside the live prototype scope.
 * Redefinition within one parameter list is a constraint violation
 * (probed: GCC "redefinition of parameter").
 */
static bool sc_parser_bind_param(ScParserState *p, uint32_t name_id,
                                 uint32_t type_id, const SC_Token *at)
{
    uint32_t index;
    SC_SymbolInsertStatus status;

    if (sc_symbol_insert(p->symbols, SC_NS_ORDINARY, name_id,
                         SC_SYMBOL_OBJECT, type_id, 0u, &status,
                         &index) != SC_OK) {
        p->oom = true;
        return false;
    }
    if (status == SC_SYMBOL_SAME_SCOPE_EXISTS) {
        SC_String name = sc_interner_spelling(p->interner, name_id);
        SC_String message = sc_parser_compose(
            p, "redefinition of parameter '", name, "'");

        sc_parser_error_at(p, at, message.data != NULL
            ? (const char *)message.data
            : "redefinition of parameter");
    }
    return true;
}

/*
 * Parameter adjustment (C23 6.7.7, probed): an array parameter
 * becomes a pointer to its (already qualified) element type; a
 * function parameter becomes a pointer to the function type.
 */
static void sc_parser_adjust_param(ScParserState *p, uint32_t *type_id)
{
    const SC_Type *record = sc_type_get(p->types, *type_id);
    uint32_t adjusted = *type_id;

    if (record != NULL && record->kind == SC_TYPE_ARRAY) {
        if (sc_type_pointer(p->types, record->base_type, 0u,
                            &adjusted) != SC_OK) {
            p->oom = true;
            return;
        }
    } else if (record != NULL && record->kind == SC_TYPE_FUNCTION) {
        if (sc_type_pointer(p->types, *type_id, 0u, &adjusted) !=
            SC_OK) {
            p->oom = true;
            return;
        }
    }
    *type_id = adjusted;
}

/*
 * Object declarations with an incomplete type are rejected unless
 * the declaration is extern or the type is an incomplete array or
 * void (GCC accepts void objects and tentative arrays; probed).
 */
static bool sc_parser_object_type_ok(ScParserState *p,
                                     const ScSpecifiers *spec,
                                     uint32_t type_id,
                                     const SC_Token *at)
{
    const SC_Type *record = sc_type_get(p->types, type_id);

    if (record == NULL || sc_type_is_complete(p->types, type_id)) {
        return true;
    }
    if ((spec->storage & SC_SC_EXTERN) != 0u) {
        return true;
    }
    if (record->kind == SC_TYPE_ARRAY || record->kind == SC_TYPE_VOID) {
        return true;
    }
    if (record->kind == SC_TYPE_STRUCT || record->kind == SC_TYPE_UNION ||
        record->kind == SC_TYPE_ENUM) {
        sc_parser_error_at(p, at,
                           "storage size of the declared object is "
                           "not known (incomplete aggregate type)");
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Declarator scan (frame machine, no host recursion)                 */
/* ------------------------------------------------------------------ */

/* Mapping of declarator applier statuses to diagnostics. */
static const char *sc_decl_status_message(SC_DeclStatus status)
{
    switch (status) {
    case SC_DECL_E_RETURN_ARRAY:
        return "a function cannot return an array type";
    case SC_DECL_E_RETURN_FUNCTION:
        return "a function cannot return a function type";
    case SC_DECL_E_ARRAY_OF_FUNCTION:
        return "an array of functions is not permitted";
    case SC_DECL_E_ARRAY_ELEMENT:
        return "an array has an incomplete element type";
    case SC_DECL_E_QUAL_RESTRICT:
        return "restrict requires a pointer type";
    case SC_DECL_E_QUAL_FUNC:
        return "ISO C forbids qualified function types";
    case SC_DECL_E_SYNTAX:
        return "internal declarator state error";
    case SC_DECL_E_RESOURCE:
        return "resource failure while building the declared type";
    default:
        return "internal declarator state error";
    }
}

/*
 * Completes one declarator: applies the op range [mark_lo, count)
 * to the frame's base type, then either appends the adjusted
 * parameter type to the owning parameter frame or binds the file
 * scope symbol. Returns false on a resource failure. On conformance
 * failures the diagnostic is emitted and the declarator is
 * abandoned (ops are rewound either way).
 */
static bool sc_parser_complete_declarator(ScParserState *p, size_t frame_ix)
{
    ScFrame *decl = &p->frames[frame_ix];
    ScFrame *below = (frame_ix > 0u) ? &p->frames[frame_ix - 1u] : NULL;
    uint32_t type_id = 0u;
    uint32_t name_id = 0u;
    SC_DeclStatus status;

    status = sc_declarator_apply(p->decl_stack, decl->mark_lo,
                                 sc_decl_stack_count(p->decl_stack), decl->base_type,
                                 &type_id, &name_id);
    if (status != SC_DECL_OK) {
        if (status == SC_DECL_E_RESOURCE) {
            p->oom = true;
        } else {
            sc_parser_error_at(p, &p->cur,
                               sc_decl_status_message(status));
        }
        (void)sc_decl_stack_rewind(p->decl_stack,
                                   decl->mark_lo);
        p->frame_count = frame_ix; /* pop this declarator frame */
        return true;
    }
    (void)sc_decl_stack_rewind(p->decl_stack, decl->mark_lo);

    if (decl->is_param) {
        /* The frame directly below is the parameter list that owns
         * this declarator. */
        if (below == NULL || below->kind != SC_FRAME_PARAMS) {
            /* Contract violation; diagnosed defensively. */
            sc_parser_error_at(p, &p->cur,
                               "internal parser state error");
            p->frame_count = frame_ix;
            return true;
        }
        sc_parser_adjust_param(p, &type_id);
        if (below->param_count >= below->param_cap &&
            !sc_parser_grow_params(p, below)) {
            p->oom = true;
            return false;
        }
        below->params[below->param_count] = type_id;
        below->param_count++;
        if (name_id != 0u) {
            if (!sc_parser_bind_param(p, name_id, type_id, &p->cur)) {
                return false;
            }
        }
        p->frame_count = frame_ix;
        return true;
    }

    /* File scope binding. An abstract declarator (no identifier) is
     * a syntax error outside parameter lists (probed: GCC "expected
     * identifier"). */
    if (name_id == 0u) {
        sc_parser_error_at(p, &p->cur,
                           "expected an identifier in the declarator");
        p->frame_count = frame_ix;
        return true;
    }
    if (!sc_parser_object_type_ok(p, &below->spec, type_id, &p->cur)) {
        p->frame_count = frame_ix;
        return true;
    }
    if (!sc_parser_bind_file_symbol(p, &below->spec, name_id, type_id,
                                    &p->cur)) {
        return false;
    }
    p->frame_count = frame_ix;
    return true;
}

/*
 * Handles one token for the top declarator frame. Returns false on
 * resource failure; otherwise the caller continues the machine.
 */
static bool sc_parser_decl_step(ScParserState *p, size_t frame_ix)
{
    ScFrame *decl = &p->frames[frame_ix];
    ScGroup *top_group;
    SC_DeclOp op;

    /* groups[0] is the implicit base level; it exists from frame
     * creation (sc_parser_open_decl pushes it). */
    top_group = &decl->groups[decl->group_count - 1u];

    switch (p->cur.kind) {
    case SC_TOKEN_STAR: {
        uint16_t quals = 0u;

        if (!sc_parser_advance(p)) {
            return false;
        }
        for (;;) {
            if (p->cur.kind == SC_TOKEN_KW_CONST) {
                quals |= SC_TYPE_QUAL_CONST;
            } else if (p->cur.kind == SC_TOKEN_KW_VOLATILE) {
                quals |= SC_TYPE_QUAL_VOLATILE;
            } else if (p->cur.kind == SC_TOKEN_KW_RESTRICT) {
                quals |= SC_TYPE_QUAL_RESTRICT;
            } else if (p->cur.kind == SC_TOKEN_KW__ATOMIC) {
                sc_parser_unsupported_at(
                    p, &p->cur,
                    "_Atomic is unsupported: atomic types are "
                    "diagnosed until a later milestone");
                sc_parser_skip_to_semicolon(p);
                sc_parser_unwind_frames(p, 0u);
                return true;
            } else {
                break;
            }
            if (!sc_parser_advance(p)) {
                return false;
            }
        }
        op.param_ids = NULL;
        op.param_count = 0u;
        op.aux_id = 0u;
        op.kind = SC_DECL_OP_POINTER;
        op.qualifiers = quals;
        if (sc_decl_stack_push(p->decl_stack, &op) !=
            SC_OK) {
            p->oom = true;
            return false;
        }
        return true;
    }
    case SC_TOKEN_IDENTIFIER: {
        SC_String spelling;
        uint32_t name_id = 0u;

        if (top_group->anchored) {
            /* A second identifier in the same declarator: `x y;`
             * has no valid parse as one declarator. */
            sc_parser_error_at(p, &p->cur,
                               "expected ',' or ';' in the "
                               "declaration");
            sc_parser_skip_to_semicolon(p);
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        if (!sc_parser_spelling(p, &spelling)) {
            p->oom = true;
            return false;
        }
        if (p->interner == NULL ||
            sc_interner_intern(p->interner, spelling, &name_id) !=
                SC_OK) {
            p->oom = true;
            return false;
        }
        op.param_ids = NULL;
        op.param_count = 0u;
        op.aux_id = name_id;
        op.kind = SC_DECL_OP_IDENT;
        op.qualifiers = 0u;
        if (sc_decl_stack_push(p->decl_stack, &op) !=
            SC_OK) {
            p->oom = true;
            return false;
        }
        top_group->anchored = true;
        if (!sc_parser_advance(p)) {
            return false;
        }
        return true;
    }
    case SC_TOKEN_LPAREN: {
        bool grouping;
        bool typedef_next = false;

        if (top_group->anchored) {
            /* Function suffix: a parameter type list starts. */
            grouping = false;
        } else {
            /* Grouping versus function suffix: one token of
             * lookahead decides (see the banner). */
            if (!sc_parser_peek(p)) {
                return false;
            }
            switch (p->look.kind) {
            case SC_TOKEN_STAR:
            case SC_TOKEN_LPAREN:
                grouping = true;
                break;
            case SC_TOKEN_RPAREN:
                grouping = !decl->abstract_ok;
                break;
            case SC_TOKEN_IDENTIFIER: {
                SC_String spelling;

                if (sc_pp_spelling(p->pp, &p->look, &spelling) ==
                    SC_OK) {
                    uint32_t id = sc_interner_lookup(p->interner,
                                                     spelling);
                    if (id != 0u) {
                        uint32_t index =
                            sc_symbol_lookup(p->symbols, SC_NS_ORDINARY,
                                             id);
                        if (index != SC_SYMBOL_INDEX_NONE &&
                            sc_symbol_get(p->symbols, index)->kind ==
                                SC_SYMBOL_TYPEDEF) {
                            typedef_next = true;
                        }
                    }
                }
                grouping = !typedef_next;
                break;
            }
            default:
                if (sc_token_is_specifier_start(p->look.kind)) {
                    grouping = false; /* a parameter list starts */
                } else {
                    sc_parser_error_at(p, &p->cur,
                                       "expected a declarator after '('");
                    sc_parser_skip_to_semicolon(p);
                    sc_parser_unwind_frames(p, 0u);
                    return true;
                }
                break;
            }
        }

        if (grouping) {
            /* The peeked token becomes the new current token through
             * advance; dropping the lookahead here would lose it. */
            op.param_ids = NULL;
            op.param_count = 0u;
            op.aux_id = 0u;
            op.kind = SC_DECL_OP_LPAREN;
            op.qualifiers = 0u;
            if (sc_decl_stack_push(p->decl_stack, &op) !=
                SC_OK) {
                p->oom = true;
                return false;
            }
            if (!sc_parser_grow_groups(p, decl)) {
                p->oom = true;
                return false;
            }
            decl->groups[decl->group_count].anchored = false;
            decl->group_count++;
            if (!sc_parser_advance(p)) {
                return false;
            }
            return true;
        }

        /* Function suffix (parameter list). */
        if (typedef_next ||
            (p->look_valid &&
             sc_token_is_specifier_start(p->look.kind) &&
             p->look.kind != SC_TOKEN_KW_STRUCT &&
             p->look.kind != SC_TOKEN_KW_UNION &&
             p->look.kind != SC_TOKEN_KW_ENUM)) {
            /* An abstract function type declarator such as
             * `int (int)` in a parameter list: the wave 4 profile
             * requires the explicit pointer form instead. The
             * deviation is recorded in plan.md. */
            sc_parser_unsupported_at(
                p, &p->cur,
                "abstract function type declarators are unsupported "
                "until milestone M5: use the explicit pointer form "
                "'(*) (parameter list)'");
            sc_parser_skip_to_semicolon(p);
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        if (!decl->abstract_ok && !top_group->anchored) {
            sc_parser_error_at(p, &p->cur, "expected an identifier");
            sc_parser_skip_to_semicolon(p);
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        /* The peeked token (when any) is the first parameter token
         * and becomes current through advance. */
        {
            size_t params_ix;
            uint32_t scope_id;

            if (!sc_parser_push_frame(p, SC_FRAME_PARAMS,
                                      &params_ix)) {
                p->oom = true;
                return false;
            }
            p->frames[params_ix].owner_frame = frame_ix;
            if (sc_symbol_scope_push(p->symbols, SC_SCOPE_PROTOTYPE,
                                     &scope_id) != SC_OK) {
                p->oom = true;
                return false;
            }
            if (!sc_parser_advance(p)) {
                return false;
            }
        }
        return true;
    }
    case SC_TOKEN_RPAREN: {
        if (decl->group_count > 1u) {
            sc_parser_drop_look(p);
            op.param_ids = NULL;
            op.param_count = 0u;
            op.aux_id = 0u;
            op.kind = SC_DECL_OP_RPAREN;
            op.qualifiers = 0u;
            if (sc_decl_stack_push(p->decl_stack, &op) !=
                SC_OK) {
                p->oom = true;
                return false;
            }
            decl->group_count--;
            decl->groups[decl->group_count - 1u].anchored = true;
            if (!sc_parser_advance(p)) {
                return false;
            }
            return true;
        }
        /* No open group: this ')' belongs to the enclosing context;
         * the declarator ends here without consuming it. */
        sc_parser_drop_look(p);
        return sc_parser_complete_declarator(p, frame_ix);
    }
    case SC_TOKEN_LBRACKET: {
        uint32_t count = SC_TYPE_ARRAY_INCOMPLETE;
        ScLiteral literal;
        bool bound_ok = true;

        sc_parser_drop_look(p);
        if (!decl->abstract_ok && !top_group->anchored) {
            sc_parser_error_at(p, &p->cur, "expected an identifier");
            sc_parser_skip_to_semicolon(p);
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        if (!sc_parser_advance(p)) {
            return false;
        }
        if (p->cur.kind == SC_TOKEN_RBRACKET) {
            count = SC_TYPE_ARRAY_INCOMPLETE;
        } else if (p->cur.kind == SC_TOKEN_STAR) {
            sc_parser_unsupported_at(
                p, &p->cur,
                "variably modified array types are unsupported: "
                "[*] is diagnosed, never treated as a fixed array");
            sc_parser_skip_bracket(p);
            count = SC_TYPE_ARRAY_INCOMPLETE;
            bound_ok = false;
        } else if (p->cur.kind == SC_TOKEN_KW_STATIC ||
                   p->cur.kind == SC_TOKEN_KW_CONST ||
                   p->cur.kind == SC_TOKEN_KW_VOLATILE ||
                   p->cur.kind == SC_TOKEN_KW_RESTRICT) {
            sc_parser_unsupported_at(
                p, &p->cur,
                "array declarator qualifiers and 'static' inside "
                "parameter brackets are unsupported until a later "
                "milestone");
            sc_parser_skip_bracket(p);
            count = SC_TYPE_ARRAY_INCOMPLETE;
            bound_ok = false;
        } else if (p->cur.kind == SC_TOKEN_PP_NUMBER ||
                   p->cur.kind == SC_TOKEN_CHAR_CONST) {
            literal = sc_parser_constant(p);
            if (!literal.ok) {
                if (literal.unsupported) {
                    sc_parser_unsupported_at(
                        p, &p->cur,
                        "this constant form is beyond the supported "
                        "basic literal form (M5 implements constant "
                        "expressions)");
                } else {
                    sc_parser_error_at(p, &p->cur,
                                       "invalid array bound literal");
                }
                sc_parser_skip_bracket(p);
                bound_ok = false;
            } else if (literal.value == 0u) {
                sc_parser_error_at(p, &p->cur,
                                   "array size must be greater than "
                                   "zero");
                sc_parser_skip_bracket(p);
                bound_ok = false;
            } else if (literal.value > (uint64_t)UINT32_MAX) {
                sc_parser_error_at(p, &p->cur,
                                   "array bound exceeds the "
                                   "implementation limit");
                sc_parser_skip_bracket(p);
                bound_ok = false;
            } else {
                count = (uint32_t)literal.value;
                if (!sc_parser_advance(p)) {
                    return false;
                }
                if (p->cur.kind != SC_TOKEN_RBRACKET) {
                    /* A literal bound followed by more tokens is a
                     * constant expression: beyond the M4 basic
                     * form, never approximated (review board W4-R1:
                     * this branch previously left bound_ok set and
                     * bound the declaration with the partial
                     * literal). */
                    sc_parser_unsupported_at(
                        p, &p->cur,
                        "array bounds beyond integer literals are "
                        "unsupported until milestone M5 (constant "
                        "expressions arrive with M5)");
                    sc_parser_skip_bracket(p);
                    bound_ok = false;
                }
            }
        } else {
            sc_parser_unsupported_at(
                p, &p->cur,
                "array bounds beyond integer literals are "
                "unsupported until milestone M5 (constant "
                "expressions arrive with M5)");
            sc_parser_skip_bracket(p);
            bound_ok = false;
        }
        if (bound_ok) {
            if (p->cur.kind == SC_TOKEN_RBRACKET) {
                if (!sc_parser_advance(p)) {
                    return false;
                }
            }
            op.param_ids = NULL;
            op.param_count = 0u;
            op.aux_id = count;
            op.kind = SC_DECL_OP_ARRAY;
            op.qualifiers = 0u;
            if (sc_decl_stack_push(p->decl_stack, &op) !=
                SC_OK) {
                p->oom = true;
                return false;
            }
        } else {
            /* The declarator is abandoned after a diagnosed bound;
             * the rest of the declaration is skipped by the caller
             * through the frame unwind below. */
            sc_parser_skip_to_semicolon(p);
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        return true;
    }
    case SC_TOKEN_COMMA:
    case SC_TOKEN_SEMICOLON:
    case SC_TOKEN_ASSIGN:
    case SC_TOKEN_LBRACE:
    case SC_TOKEN_EOF:
        sc_parser_drop_look(p);
        if (decl->group_count > 1u) {
            /* An unterminated paren group: the declarator is not
             * well formed (probed: GCC reports a missing ')'). */
            if (p->cur.kind == SC_TOKEN_EOF) {
                sc_parser_error_at(p, &p->cur,
                                   "unexpected end of file inside a "
                                   "declarator");
            } else {
                sc_parser_error_at(p, &p->cur, "expected ')'");
                sc_parser_skip_to_semicolon(p);
            }
            sc_parser_unwind_frames(p, 0u);
            return true;
        }
        return sc_parser_complete_declarator(p, frame_ix);
    default:
        sc_parser_error_at(p, &p->cur,
                           "unexpected token in the declarator");
        sc_parser_skip_to_semicolon(p);
        sc_parser_unwind_frames(p, 0u);
        return true;
    }
}

/* Opens one declarator scan frame on top of the given base type. */
static bool sc_parser_open_decl(ScParserState *p, uint32_t base_type,
                                bool abstract_ok, bool is_param)
{
    size_t ix;

    if (!sc_parser_push_frame(p, SC_FRAME_DECL, &ix)) {
        p->oom = true;
        return false;
    }
    p->frames[ix].base_type = base_type;
    p->frames[ix].abstract_ok = abstract_ok;
    p->frames[ix].is_param = is_param;
    p->frames[ix].mark_lo = sc_decl_stack_count(p->decl_stack);
    if (!sc_parser_grow_groups(p, &p->frames[ix])) {
        p->oom = true;
        return false;
    }
    p->frames[ix].groups[0].anchored = false;
    p->frames[ix].group_count = 1u;
    return true;
}

/*
 * Handles one token for the top parameter list frame. Returns false
 * on resource failure.
 */
static bool sc_parser_params_step(ScParserState *p, size_t frame_ix)
{
    ScFrame *params = &p->frames[frame_ix];
    ScSpecifiers spec;
    ScSpecOutcome outcome;
    uint32_t scope_id;

    switch (p->cur.kind) {
    case SC_TOKEN_RPAREN: {
        SC_DeclOp op;

        sc_parser_drop_look(p);
        /* Close the list: push the FUNCTION op into the owning
         * declarator's op sequence, pop the prototype scope, pop
         * this frame. */
        op.param_ids = params->params;
        op.param_count = params->param_count;
        op.aux_id = 0u;
        op.kind = SC_DECL_OP_FUNCTION;
        op.qualifiers = 0u;
        if (sc_decl_stack_push(p->decl_stack, &op) !=
            SC_OK) {
            p->oom = true;
            return false;
        }
        if (params->param_count > 1u) {
            /* 'void' must be the only parameter (probed). After the
             * diagnosis the void entries are dropped so the FUNCTION
             * op stays well formed for the applier (a broken list
             * would otherwise surface as a resource rejection). */
            size_t kept = 0u;
            bool diagnosed = false;

            for (size_t i = 0u; i < params->param_count; ++i) {
                const SC_Type *record =
                    sc_type_get(p->types, params->params[i]);

                if (record != NULL && record->kind == SC_TYPE_VOID) {
                    if (!diagnosed) {
                        sc_parser_error_at(p, &p->cur,
                                           "'void' must be the only "
                                           "parameter");
                        diagnosed = true;
                    }
                    continue; /* drop the invalid void entry */
                }
                params->params[kept] = params->params[i];
                kept++;
            }
            if (diagnosed) {
                params->param_count = kept;
            }
        }
        if (sc_symbol_scope_pop(p->symbols) != SC_OK) {
            p->oom = true;
            return false;
        }
        p->frame_count = frame_ix;
        if (!sc_parser_advance(p)) {
            return false;
        }
        return true;
    }
    case SC_TOKEN_COMMA:
        sc_parser_drop_look(p);
        if (!sc_parser_advance(p)) {
            return false;
        }
        return true;
    case SC_TOKEN_ELLIPSIS:
        sc_parser_unsupported_at(
            p, &p->cur,
            "variadic function declarations are unsupported until "
            "the ABI milestone implements the va_list calling "
            "convention");
        sc_parser_drop_look(p);
        if (!sc_parser_advance(p)) {
            return false;
        }
        /* Skip to the closing ')' so the list still closes. */
        while (p->cur.kind != SC_TOKEN_RPAREN &&
               p->cur.kind != SC_TOKEN_EOF) {
            if (!sc_parser_advance(p)) {
                return false;
            }
        }
        return true;
    case SC_TOKEN_EOF:
        sc_parser_error_at(p, &p->cur,
                           "unexpected end of file inside a "
                           "parameter list");
        sc_parser_unwind_frames(p, 0u);
        return true;
    default:
        break;
    }

    /* Start one parameter: specifiers, then an optional declarator.
     * The parameter list continues at the next ',' or ')'. */
    outcome = sc_parser_collect_specifiers(p, &spec, true);
    if (outcome == SC_SPEC_DONE_SKIP) {
        /* Skip to the list delimiter and keep the list parseable. */
        while (p->cur.kind != SC_TOKEN_RPAREN &&
               p->cur.kind != SC_TOKEN_COMMA &&
               p->cur.kind != SC_TOKEN_EOF) {
            if (!sc_parser_advance(p)) {
                return false;
            }
        }
        if (p->cur.kind == SC_TOKEN_COMMA) {
            if (!sc_parser_advance(p)) {
                return false;
            }
        }
        return true;
    }

    /*
     * Qualified lone void (review board W4-R1; GCC probe: `int
     * f(const void);` is rejected with "'void' as only parameter may
     * not be qualified", while the unqualified lone void is the
     * prototype-normalized zero-parameter form).
     */
    {
        const SC_Type *record = sc_type_get(p->types, spec.base_type);

        if (record != NULL && record->kind == (uint16_t)SC_TYPE_VOID &&
            record->qualifiers != SC_TYPE_QUAL_NONE) {
            sc_parser_error_at(p, &p->cur,
                               "'void' as only parameter may not be"
                               " qualified");
            /* Skip to the list delimiter and keep the list
             * parseable (mirrors the DONE_SKIP recovery below). */
            while (p->cur.kind != SC_TOKEN_RPAREN &&
                   p->cur.kind != SC_TOKEN_COMMA &&
                   p->cur.kind != SC_TOKEN_EOF) {
                if (!sc_parser_advance(p)) {
                    return false;
                }
            }
            if (p->cur.kind == SC_TOKEN_COMMA) {
                if (!sc_parser_advance(p)) {
                    return false;
                }
            }
            return true;
        }
    }

    if (p->cur.kind == SC_TOKEN_STAR || p->cur.kind == SC_TOKEN_LPAREN ||
        p->cur.kind == SC_TOKEN_IDENTIFIER ||
        p->cur.kind == SC_TOKEN_LBRACKET) {
        return sc_parser_open_decl(p, spec.base_type, true, true);
    }

    /* Abstract parameter with no declarator: the specifier type is
     * the parameter type. */
    sc_parser_adjust_param(p, &spec.base_type);
    if (params->param_count >= params->param_cap &&
        !sc_parser_grow_params(p, params)) {
        p->oom = true;
        return false;
    }
    params->params[params->param_count] = spec.base_type;
    params->param_count++;
    (void)scope_id;
    return true;
}

/* ------------------------------------------------------------------ */
/* static_assert                                                      */
/* ------------------------------------------------------------------ */

/*
 * Parses one static_assert declaration in the M4 basic form (design
 * 1.4: "required in basic form"): static_assert ( literal [ ,
 * string-literal ] ) ; under both spellings. A zero value is the
 * failed assertion (C23 6.7.11); a nonzero value passes. Conditions
 * beyond integer and character literals are diagnosed as
 * unsupported until milestone M5 (recorded deviation).
 */
static bool sc_parser_static_assert(ScParserState *p)
{
    SC_Token at = p->cur;
    ScLiteral literal;
    SC_String message;
    SC_ArenaMark mark;
    bool has_message = false;

    if (!sc_parser_advance(p)) {
        return false;
    }
    if (p->cur.kind != SC_TOKEN_LPAREN) {
        sc_parser_error_at(p, &p->cur,
                           "expected '(' after static_assert");
        sc_parser_skip_to_semicolon(p);
        return true;
    }
    if (!sc_parser_advance(p)) {
        return false;
    }

    if (p->cur.kind != SC_TOKEN_PP_NUMBER &&
        p->cur.kind != SC_TOKEN_CHAR_CONST) {
        sc_parser_unsupported_at(
            p, &p->cur,
            "static_assert conditions beyond integer and character "
            "literals are unsupported until milestone M5");
        sc_parser_skip_to_semicolon(p);
        return true;
    }
    literal = sc_parser_constant(p);
    if (!literal.ok) {
        if (literal.unsupported) {
            sc_parser_unsupported_at(
                p, &p->cur,
                "this constant form is beyond the supported basic "
                "literal form (M5 implements constant expressions)");
        } else {
            sc_parser_error_at(p, &p->cur,
                               "invalid static_assert constant");
        }
        sc_parser_skip_to_semicolon(p);
        return true;
    }
    if (!sc_parser_advance(p)) {
        return false;
    }

    if (p->cur.kind != SC_TOKEN_COMMA &&
        p->cur.kind != SC_TOKEN_RPAREN) {
        /* The condition continues past one literal: a constant
         * expression, unsupported until M5 (probed: GCC accepts). */
        sc_parser_unsupported_at(
            p, &p->cur,
            "static_assert conditions beyond integer and character "
            "literals are unsupported until milestone M5 (constant "
            "expressions arrive with M5)");
        sc_parser_skip_to_semicolon(p);
        return true;
    }

    if (p->cur.kind == SC_TOKEN_COMMA) {
        if (!sc_parser_advance(p)) {
            return false;
        }
        if (p->cur.kind != SC_TOKEN_STRING_CONST) {
            sc_parser_error_at(p, &p->cur,
                               "expected a string literal as the "
                               "static_assert message");
            sc_parser_skip_to_semicolon(p);
            return true;
        }
        if (!sc_parser_spelling(p, &message)) {
            p->oom = true;
            return false;
        }
        has_message = true;
        if (!sc_parser_advance(p)) {
            return false;
        }
    }
    if (p->cur.kind != SC_TOKEN_RPAREN) {
        sc_parser_error_at(p, &p->cur,
                           "expected ')' to close the static_assert");
        sc_parser_skip_to_semicolon(p);
        return true;
    }
    if (!sc_parser_advance(p)) {
        return false;
    }
    if (p->cur.kind != SC_TOKEN_SEMICOLON) {
        sc_parser_error_at(p, &p->cur,
                           "expected ';' after the static_assert");
        sc_parser_skip_to_semicolon(p);
        return true;
    }
    if (!sc_parser_advance(p)) {
        return false;
    }

    if (literal.value == 0u) {
        mark = sc_arena_mark(&p->scratch);
        if (has_message) {
            SC_String composed = sc_parser_compose(
                p, "static assertion failed: ", message, "");
            sc_parser_error_loc(p, sc_parser_location(p, &at),
                                composed.data != NULL
                                    ? (const char *)composed.data
                                    : "static assertion failed");
        } else {
            sc_parser_error_loc(p, sc_parser_location(p, &at),
                                "static assertion failed");
        }
        (void)sc_arena_rewind(&p->scratch, mark);
        return true;
    }
    p->decl_count++;
    return true;
}

/* ------------------------------------------------------------------ */
/* Public interface                                                   */
/* ------------------------------------------------------------------ */

SC_Parser *sc_parser_create(SC_Preprocessor *pp, SC_TypeTable *types,
                            SC_SymbolTable *symbols)
{
    ScParserState *p = &sc_parser_instance;

    if (pp == NULL || types == NULL || symbols == NULL) {
        return NULL;
    }
    if (p->live) {
        return NULL;
    }
    if (sc_arena_init(&p->scratch, 0u, 0u) != SC_OK) {
        return NULL;
    }
    p->live = true;
    p->pp = pp;
    p->types = types;
    p->symbols = symbols;
    p->interner = NULL;
    p->interner_resolved = false;
    p->decl_stack = sc_decl_stack_singleton();
    p->owns_decl_stack = false;
    if (p->decl_stack == NULL) {
        p->decl_stack = sc_decl_stack_create();
        p->owns_decl_stack = true;
        if (p->decl_stack == NULL) {
            sc_arena_destroy(&p->scratch);
            p->live = false;
            return NULL;
        }
    }
    p->cur.kind = SC_TOKEN_EOF;
    p->cur.flags = 0u;
    p->look.kind = SC_TOKEN_EOF;
    p->look.flags = 0u;
    p->look_valid = false;
    p->frames = NULL;
    p->frame_count = 0u;
    p->frame_cap = 0u;
    p->error_count = 0u;
    p->decl_count = 0u;
    p->rejected_count = 0u;
    p->oom = false;
    return (SC_Parser *)p;
}

void sc_parser_destroy(SC_Parser *parser)
{
    ScParserState *p = &sc_parser_instance;

    (void)parser;
    if (!p->live) {
        return;
    }
    sc_arena_destroy(&p->scratch);
    if (p->owns_decl_stack) {
        sc_decl_stack_destroy(p->decl_stack);
    }
    p->decl_stack = NULL;
    p->owns_decl_stack = false;
    p->live = false;
    p->pp = NULL;
    p->types = NULL;
    p->symbols = NULL;
    p->interner = NULL;
    p->interner_resolved = false;
    p->frames = NULL;
    p->frame_count = 0u;
    p->frame_cap = 0u;
}

SC_Status sc_parser_run(SC_Parser *parser)
{
    ScParserState *p = &sc_parser_instance;

    if (parser == NULL || !p->live) {
        return SC_INVALID_ARGUMENT;
    }

    p->error_count = 0u;
    p->decl_count = 0u;
    p->rejected_count = 0u;
    p->oom = false;
    sc_parser_unwind_frames(p, 0u);
    sc_decl_stack_reset(p->decl_stack);

    /* Pull the first token; the interner exists once the
     * preprocessor start sequence has run. */
    if (!sc_parser_pull(p)) {
        return SC_OUT_OF_MEMORY;
    }
    sc_parser_resolve_interner(p);

    while (!p->oom && p->cur.kind != SC_TOKEN_EOF) {
        if (p->frame_count == 0u) {
            /* Top of the translation unit. */
            if (p->cur.kind == SC_TOKEN_KW_STATIC_ASSERT ||
                p->cur.kind == SC_TOKEN_KW__STATIC_ASSERT) {
                if (!sc_parser_static_assert(p)) {
                    break;
                }
                continue;
            }
            if (p->cur.kind == SC_TOKEN_LBRACKET) {
                /* Real peek: the lookahead is not otherwise live at
                 * the TU top (review board W4-R1 F15: the old
                 * look_valid test was always false here, so [[...]]
                 * fell to the generic messages instead of the
                 * attribute diagnosis). */
                bool is_attribute = false;

                if (sc_parser_peek(p)) {
                    is_attribute = p->look.kind == SC_TOKEN_LBRACKET;
                    sc_parser_drop_look(p);
                }
                if (is_attribute) {
                    sc_parser_unsupported_at(
                        p, &p->cur,
                        "attribute specifiers are unsupported until "
                        "a later milestone");
                    sc_parser_skip_to_semicolon(p);
                    continue;
                }
            }
            if (!sc_token_is_specifier_start(p->cur.kind) &&
                p->cur.kind != SC_TOKEN_IDENTIFIER) {
                sc_parser_error_at(p, &p->cur,
                                   "expected a declaration");
                /* Recover: skip to the next ';' but always make
                 * progress (an EOF token stops the loop). */
                sc_parser_skip_to_semicolon(p);
                continue;
            }

            {
                ScSpecifiers spec;
                ScSpecOutcome outcome;
                size_t tu_ix;

                outcome = sc_parser_collect_specifiers(p, &spec, false);
                if (outcome == SC_SPEC_DONE_SKIP) {
                    sc_parser_skip_to_semicolon(p);
                    continue;
                }
                if (p->cur.kind == SC_TOKEN_SEMICOLON) {
                    /* Declaration with no declarators (int; struct
                     * tag;). The tag binding already happened in
                     * the collector. */
                    p->decl_count++;
                    if (!sc_parser_advance(p)) {
                        break;
                    }
                    continue;
                }
                if (p->cur.kind == SC_TOKEN_LBRACKET) {
                    bool is_attribute = false;

                    if (sc_parser_peek(p)) {
                        is_attribute =
                            p->look.kind == SC_TOKEN_LBRACKET;
                        sc_parser_drop_look(p);
                    }
                    if (is_attribute) {
                        sc_parser_unsupported_at(
                            p, &p->cur,
                            "attribute specifiers are unsupported"
                            " until a later milestone");
                        sc_parser_skip_to_semicolon(p);
                        continue;
                    }
                }
                if (!sc_parser_push_frame(p, SC_FRAME_TU, &tu_ix)) {
                    p->oom = true;
                    break;
                }
                p->frames[tu_ix].spec = spec;
                p->frames[tu_ix].scratch_mark =
                    sc_arena_mark(&p->scratch);
                p->frames[tu_ix].mark_lo =
                    sc_decl_stack_count(p->decl_stack);
                if (!sc_parser_open_decl(p, spec.base_type, false,
                                         false)) {
                    break;
                }
                continue;
            }
        }

        /* Frame machine step. */
        {
            size_t top_ix = p->frame_count - 1u;

            switch (p->frames[top_ix].kind) {
            case SC_FRAME_DECL:
                if (!sc_parser_decl_step(p, top_ix)) {
                    break;
                }
                break;
            case SC_FRAME_PARAMS:
                if (!sc_parser_params_step(p, top_ix)) {
                    break;
                }
                break;
            case SC_FRAME_TU:
                /* The declarator frame above just completed on a
                 * list separator or end token. Handle the
                 * declaration level here. */
                {
                    ScFrame *tu = &p->frames[top_ix];
                    uint16_t kind = p->cur.kind;

                    if (kind == SC_TOKEN_COMMA) {
                        if (!sc_parser_advance(p)) {
                            break;
                        }
                        if (!sc_parser_open_decl(
                                p, tu->spec.base_type, false,
                                false)) {
                            break;
                        }
                        continue;
                    }
                    if (kind == SC_TOKEN_SEMICOLON) {
                        if (!sc_parser_advance(p)) {
                            break;
                        }
                        p->decl_count++;
                        (void)sc_arena_rewind(&p->scratch,
                                              tu->scratch_mark);
                        (void)sc_decl_stack_rewind(
                            p->decl_stack, tu->mark_lo);
                        sc_parser_unwind_frames(p, 0u);
                        continue;
                    }
                    if (kind == SC_TOKEN_ASSIGN) {
                        sc_parser_unsupported_at(
                            p, &p->cur,
                            "initializers are unsupported until "
                            "milestone M5 (expression evaluation "
                            "arrives with M5)");
                        sc_parser_skip_to_semicolon(p);
                        (void)sc_arena_rewind(&p->scratch,
                                              tu->scratch_mark);
                        (void)sc_decl_stack_rewind(
                            p->decl_stack, tu->mark_lo);
                        sc_parser_unwind_frames(p, 0u);
                        continue;
                    }
                    if (kind == SC_TOKEN_LBRACE) {
                        /* The declarator bound a function symbol;
                         * the compound statement body is M6 work.
                         * Skip the body at the token level and end
                         * the declaration. */
                        sc_parser_unsupported_at(
                            p, &p->cur,
                            "function definitions are unsupported "
                            "until milestone M6 (compound "
                            "statements arrive with M6)");
                        sc_parser_skip_braces(p);
                        p->decl_count++;
                        (void)sc_arena_rewind(&p->scratch,
                                              tu->scratch_mark);
                        (void)sc_decl_stack_rewind(
                            p->decl_stack, tu->mark_lo);
                        sc_parser_unwind_frames(p, 0u);
                        continue;
                    }
                    if (kind == SC_TOKEN_EOF) {
                        sc_parser_error_at(p, &p->cur,
                                           "expected ';' at the end "
                                           "of the declaration");
                        (void)sc_arena_rewind(&p->scratch,
                                              tu->scratch_mark);
                        sc_parser_unwind_frames(p, 0u);
                        continue;
                    }
                    /* Anything else after a completed declarator. */
                    sc_parser_error_at(p, &p->cur,
                                       "expected ',' or ';' after "
                                       "the declaration");
                    sc_parser_skip_to_semicolon(p);
                    (void)sc_arena_rewind(&p->scratch,
                                          tu->scratch_mark);
                    (void)sc_decl_stack_rewind(
                        p->decl_stack, tu->mark_lo);
                    sc_parser_unwind_frames(p, 0u);
                    continue;
                }
            default:
                break;
            }
        }
    }

    if (p->frame_count > 0u && !p->oom &&
        p->cur.kind == SC_TOKEN_EOF) {
        sc_parser_error_at(p, &p->cur,
                           "unexpected end of file inside a "
                           "declaration");
        sc_parser_unwind_frames(p, 0u);
    }

    if (p->oom) {
        sc_diag_emit(SC_DIAG_FATAL,
                     (SC_SourceLocation){ .file_id = 0u, .line = 0u,
                                          .column = 0u },
                     sc_parser_cstr("spaceyc: resource failure while "
                                    "parsing the translation unit"));
        return SC_OUT_OF_MEMORY;
    }
    return (p->error_count > 0u) ? SC_ERROR : SC_OK;
}

uint32_t sc_parser_error_count(const SC_Parser *parser)
{
    const ScParserState *p = &sc_parser_instance;

    (void)parser;
    return p->error_count;
}

uint32_t sc_parser_decl_count(const SC_Parser *parser)
{
    const ScParserState *p = &sc_parser_instance;

    (void)parser;
    return p->decl_count;
}

uint32_t sc_parser_rejected_count(const SC_Parser *parser)
{
    const ScParserState *p = &sc_parser_instance;

    (void)parser;
    return p->rejected_count;
}

