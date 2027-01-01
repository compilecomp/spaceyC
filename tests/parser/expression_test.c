/*
 * Expression engine tests (src/expression.h and the internal seam
 * src/expression_internal.h; design sections 2.3, 2.4, 3.6; the
 * W5-C2 test brief).
 *
 * Scope: the constant only configuration (sc_expr_parse_constant
 * over a preprocessor, an interner, a type table, and a symbol
 * table) and the general configuration (sc_expr_parse_assignment
 * and sc_expr_parse_expression over the same singletons plus the
 * online selector, the allocator, and one spool). Every literal
 * form, the first fit typing boundaries, the flat precedence
 * battery, the constant restriction negatives, and the emitted
 * record shapes of the reduction time selector are asserted
 * against the generated x86-64 description identities pinned in
 * src/target_x86_64.h (tests may name target constants; the
 * compiler modules may not).
 *
 * Singleton discipline (the orchestrator's recorded facts, all
 * verified by probe before this suite was written): the source
 * manager, the interner, the type table, the symbol table, the
 * preprocessor, the spool, the allocator, the selector, and the
 * expression engine are reinit singletons. The preprocessor
 * creates its interner LAZILY on the first sc_pp_next call
 * (src/preprocessor.c sc_pp_start), that creation WIPES every
 * previously interned id, and the interner ADDRESS is stable.
 * Tests therefore obtain the interner pointer through
 * sc_interner_create() BEFORE the first pull and bind object
 * symbols to the ids the POST START interner assigns: identifiers
 * intern in pull order, so in "x + y * 2" the name x receives id
 * 1 and y receives id 2. The symbol table is filled before the
 * parse; symbol index 0 is the first insert and the engine's
 * memory operands encode the symbol index plus one (a settled
 * encoding, src/expression.c around line 1808). One engine per
 * test: create, parse, destroy, in that order, mirroring the
 * lifecycle discipline of tests/regalloc/regalloc_test.c.
 *
 * TYPE NAME CALLBACK PROTOCOL (read from the two call sites in
 * src/expression.c before writing this file; the tests implement
 * exactly this protocol):
 *   - sizeof and alignof type forms: the engine consumes the
 *     keyword and the '(' itself, then looks one token PAST the
 *     paren (a type start selects the type form; anything else
 *     is the sizeof expression form). At the callback invocation
 *     the engine's PRIVATE lookahead holds the
 *     FIRST TOKEN OF THE TYPE NAME and the preprocessor stands on
 *     the token AFTER it. The callback cannot see that
 *     first token (the preprocessor has no pushback), so the
 *     registered callback consumes the remaining type tokens
 *     through the closing ')' with sc_pp_next and returns the
 *     type id the test interned for the spelling it wrote. After
 *     the callback the engine REFETCHES its lookahead (the
 *     have_cur = false reset at both call sites), so the token
 *     after the ')' is examined normally and the type form works
 *     in ANY operand position, not only trailing: the
 *     "sizeof(int)*2" pin below folds to 8, not 4.
 *   - the cast site: the engine consumes the '(' FIRST and then
 *     runs the type start test on the NEXT token, so the cast
 *     path is REACHABLE and the callback runs with the same
 *     first-type-token-in-lookahead position as the sizeof site;
 *     after the callback the lookahead is refetched and the cast
 *     operand parses normally. Pinned by
 *     const_gap_cast_unreachable and general_gap_cast (both keep
 *     their gap era names and record the repaired behavior).
 *
 * REPAIRED CONTRACT GAPS (each was pinned as an open gap by the
 * W5-C2 draft of this suite and repaired in the W5-F1 review
 * cycle; the pinning tests keep their gap era names and now
 * assert the repaired behavior):
 *   1. Group close: a ')' reduces everything above the innermost
 *      GROUP marker before popping it, so parenthesized
 *      subexpressions with operators inside fold and emit
 *      correctly (the old close only fired when the GROUP entry
 *      was the operator stack top). Pinned by
 *      const_gap_group_close.
 *   2. Conditional reduce: the COND_MID reducer reads the COND
 *      entry at ops_count - 2u (the COND_MID entry itself is
 *      still on the stack; the caller pops it after the
 *      reduction), so a?b:c folds and emits instead of latching
 *      a silent error. Pinned by const_gap_conditional_operator
 *      and general_gap_conditional.
 *   3. Short circuit: the reduce shares the common result push,
 *      and the pop count follows the entry mode (two values for a
 *      DECIDED entry whose left stayed on the stack, one for a
 *      register condition whose left the push site consumed), so
 *      x&&y and x||0 parse, emit the branch sequence, and return
 *      a register result. Pinned by
 *      const_gap_dead_branch_suppression and
 *      general_gap_shortcircuit.
 *   4. The C23 z suffix family reaches the constant layer: the
 *      lexer produces "1zu" as ONE pp-number token and the SUF_Z
 *      typing gives unsigned long (probed against gcc; see
 *      const_z_suffix_lexer_gap).
 *   5. Postfix increment yields the OLD value: reduce_incdec
 *      keeps the loaded old value in the live set across the ADD
 *      and STORE emissions and pops it only after the store
 *      completes, so x++ carries the pre-increment value (and
 *      ++x the new value) with the object's type. Pinned by
 *      general_compound_and_incdec_records.
 *   6. The assignment value descriptor: the STORE emission
 *      produces no selector result descriptor, so store_lvalue
 *      publishes the converted value itself (C23 6.5.16); x=y
 *      evaluates to the stored value. Pinned by
 *      general_store_records.
 *
 * GCC 14.2 probe record (gcc -std=c23 -pedantic-errors
 * -fsyntax-only; each result is repeated at the test that encodes
 * it): 1zu accepted, type unsigned long; (char)0xff == -1 and
 * '\xff' == -1 accepted (plain char signed); sizeof(0xFFFFFFFF)
 * == 4 accepted and _Generic(0xFFFFFFFF, unsigned int: 1)
 * accepted; int a[1<<2+3] accepted (32 elements); (7&3^1|2) == 2
 * accepted; int x[(1/0)&&0] rejected (the left operand is
 * evaluated, division by zero); (0&&(1/0))==0 accepted (the dead
 * right operand is suppressed); int x[1?2:1/0] and int x[0?1/0:2]
 * accepted (the untaken arm is suppressed); _Static_assert(1?2:3)
 * accepted; sizeof('a') == 4
 * accepted; _Generic(1u+2, unsigned int: 1) accepted;
 * _Generic(9223372036854775808ULL, unsigned long long: 1)
 * accepted; _Generic(2147483648, long: 1) accepted; -1>>1 == -1
 * accepted (arithmetic shift); _Generic(~0U, unsigned int: 1)
 * accepted; _Generic(18446744073709551615u, unsigned long: 1)
 * accepted; _Generic(true, bool: 1) accepted; sizeof(char*) == 8
 * accepted; _Generic(0123, int: 1) accepted; 0b101010 == 42
 * accepted; 1'000'000 == 1000000 accepted; _Generic(123L, long:
 * 1) and _Generic(123ULL, unsigned long long: 1) accepted;
 * 2*3%4 == 2, 10-3-2 == 5, 1<2==1, !0==1 accepted;
 * 9223372036854775807+1 rejected (signed overflow);
 * int a[2000000000+2000000000] rejected (integer overflow in an
 * int expression, then a negative array size);
 * _Static_assert((_Bool)2 == 1, "") accepted (bool conversion
 * normalizes); int a[0x8000000000000000L] accepted with the
 * literal of type unsigned long (gcc's complaint is the array
 * size, never the literal); _Alignof(struct s) with an
 * incomplete tag rejected ("invalid application of '_Alignof' to
 * incomplete type"); (void)0?1:2 rejected ("void value not
 * ignored as it ought to be"); !(void)0 rejected ("invalid use
 * of void expression"); int x[1<<64] rejected (shift count).
 *
 * Test infrastructure: temp files live under build/ through the
 * scstd file layer (the preprocessor_test pattern); the spool
 * uses the same directory. No stdio, no heap, no recursion; the
 * counting diagnostic sink is the only side channel. The suite
 * runs from the repository root (the make harness does).
 */

#include "expression.h"
#include "instruction.h"
#include "instruction_select.h"
#include "interner.h"
#include "preprocessor.h"
#include "regalloc.h"
#include "source.h"
#include "symbol.h"
#include "target.h"
#include "target_x86_64.h"
#include "token.h"
#include "type.h"
#include "scstd/arena.h"
#include "scstd/diagnostic.h"
#include "scstd/file.h"
#include "test_harness.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

/* ---------------------------------------------------------------- */
/* Shared helpers                                                    */
/* ---------------------------------------------------------------- */

static size_t ex_strlen(const char *s)
{
    size_t n = 0u;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static SC_String ex_str(const char *s)
{
    SC_String out;

    out.data = s;
    out.length = ex_strlen(s);
    return out;
}

/* Diagnostic capture: counts error diagnostics and copies the
 * last message (the parser_test pattern; the count is reset by
 * expr_run_begin so a test reads its own delta directly). */
#define EX_MAX_MESSAGE 160u
static uint32_t ex_diag_errors;
static char ex_last_message[EX_MAX_MESSAGE];
static size_t ex_last_message_len;

static void ex_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                    SC_String message, void *user)
{
    size_t bounded;
    size_t i;

    (void)location;
    (void)user;
    if (kind != SC_DIAG_ERROR && kind != SC_DIAG_FATAL) {
        return;
    }
    ++ex_diag_errors;
    bounded = message.length;
    if (bounded > EX_MAX_MESSAGE - 1u) {
        bounded = EX_MAX_MESSAGE - 1u;
    }
    for (i = 0u; i < bounded; ++i) {
        ex_last_message[i] = message.data[i];
    }
    ex_last_message_len = bounded;
    ex_last_message[bounded] = '\0';
}

static bool ex_message_contains(const char *needle)
{
    size_t needle_len = ex_strlen(needle);
    size_t i;

    if (ex_last_message_len < needle_len) {
        return false;
    }
    for (i = 0u; i + needle_len <= ex_last_message_len; ++i) {
        size_t j = 0u;

        while (j < needle_len
               && ex_last_message[i + j] == needle[j]) {
            ++j;
        }
        if (j == needle_len) {
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------- */
/* The type name callback (the protocol in the file header)          */
/* ---------------------------------------------------------------- */

typedef struct {
    SC_Preprocessor *pp;
    uint32_t forced_id;
    uint32_t calls;
} ExTypenameCtx;

static ExTypenameCtx ex_typename_ctx;

/*
 * Consumes the tokens after the engine's lookahead through the
 * closing ')' and returns the type id the test interned for the
 * spelling it wrote into the source. The engine's lookahead holds
 * the first type token and cannot be read here (no pushback), so
 * the forced id is the only way a test can name a type; the
 * consumption still leaves the preprocessor exactly where the
 * engine's contract expects.
 */
static SC_Status ex_typename_callback(void *context,
                                      const SC_Token *first,
                                      uint32_t *out_type_id)
{
    ExTypenameCtx *ctx = context;
    SC_Token token = *first;

    for (;;) {
        if (token.kind == SC_TOKEN_EOF) {
            return SC_ERROR;
        }
        if (token.kind == SC_TOKEN_RPAREN) {
            break;
        }
        if (sc_pp_next(ctx->pp, &token) != SC_OK) {
            return SC_ERROR;
        }
    }
    ++ctx->calls;
    *out_type_id = ctx->forced_id;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* The run driver                                                     */
/* ---------------------------------------------------------------- */

#define EX_MAX_RECORDS 64u
#define EX_MAIN_PATH "build/expression_test_main.c"

typedef struct {
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    uint32_t file_id;
    SC_Preprocessor *pp;
    SC_Interner *interner;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Arena scratch;          /* engine and backend workspace    */
    const SC_TargetDesc *target;
    SC_Spool *spool;           /* general mode only               */
    SC_RegAlloc *alloc;        /* general mode only               */
    SC_Selector *sel;          /* general mode only               */
    SC_ExprEngine *engine;
    bool general;
    bool live;
    /* captured results */
    SC_ConstResult const_result;
    SC_Value value;
    SC_Status parse_status;
    uint64_t stat_folded;
    uint64_t stat_emitted;
    uint64_t stat_expressions;
    uint32_t stat_depth;
    /* the record stream between the structural delimiters */
    SC_Instruction records[EX_MAX_RECORDS];
    size_t record_count;
    SC_Status finalize_status;
} ExRun;

static bool ex_write_main_file(const char *content)
{
    SC_File file;
    size_t written = 0u;
    size_t len = ex_strlen(content);

    if (mkdir("build", 0775) != 0 && errno != EEXIST) {
        return false;
    }
    (void)sc_file_unlink(ex_str(EX_MAIN_PATH));
    if (sc_file_open(&file, ex_str(EX_MAIN_PATH), true, true, true,
                     true) != SC_OK) {
        return false;
    }
    if (sc_file_write(&file, content, len, &written) != SC_OK
        || written != len) {
        sc_file_close(&file);
        return false;
    }
    sc_file_close(&file);
    return true;
}

/*
 * Creates every singleton one constant or general run needs, in
 * dependency order: the source manager with the registered and
 * mapped main file, the preprocessor, the interner POINTER (the
 * address stays valid across the preprocessor's lazy start), the
 * type table (builtin rows interned), the symbol table (the file
 * scope is pushed by create), and, in general mode, the target
 * description, the scratch arena, the spool, the allocator, and
 * the selector. The engine is created by the caller so tests can
 * intern types and insert symbols first.
 */
static bool ex_run_begin(ExRun *r, const char *source, bool general)
{
    SC_PreprocessorInput input;

    r->mgr = NULL;
    r->pp = NULL;
    r->interner = NULL;
    r->types = NULL;
    r->symbols = NULL;
    r->target = NULL;
    r->spool = NULL;
    r->alloc = NULL;
    r->sel = NULL;
    r->engine = NULL;
    r->general = general;
    r->live = true;
    r->const_result.status = SC_ERROR;
    r->const_result.is_constant = false;
    r->const_result.is_unsigned = false;
    r->const_result.bits = 0u;
    r->const_result.type_id = SC_TYPE_ID_NONE;
    r->value.type_id = 0u;
    r->value.location = -1;
    r->value.escape_value_node = SC_ESCAPE_NODE_NONE;
    r->value.object_node = SC_ESCAPE_NODE_NONE;
    r->value.kind = (uint8_t)SC_LOC_IMMEDIATE;
    r->value.flags = 0u;
    r->value.reserved = 0u;
    r->value.u.scalar = 0u;
    r->parse_status = SC_ERROR;
    r->stat_folded = 0u;
    r->stat_emitted = 0u;
    r->stat_expressions = 0u;
    r->stat_depth = 0u;
    r->record_count = 0u;
    r->finalize_status = SC_ERROR;

    ex_diag_errors = 0u;
    ex_last_message_len = 0u;
    ex_last_message[0] = '\0';
    ex_typename_ctx.pp = NULL;
    ex_typename_ctx.forced_id = 0u;
    ex_typename_ctx.calls = 0u;
    (void)sc_diag_init(ex_sink, NULL);

    if (!ex_write_main_file(source)) {
        return false;
    }
    r->mgr = sc_source_create();
    if (r->mgr == NULL
        || sc_source_register(r->mgr, ex_str(EX_MAIN_PATH),
                              &r->file_id) != SC_OK
        || sc_source_map(r->mgr, r->file_id, &r->mapping) != SC_OK) {
        return false;
    }
    input.file_id = r->file_id;
    input.path = ex_str(EX_MAIN_PATH);
    input.input = &r->mapping;
    r->pp = sc_pp_create(&input);
    if (r->pp == NULL) {
        return false;
    }
    /* The interner pointer for the engine: the preprocessor's
     * lazy start reinits the singleton at this same address and
     * assigns the pull order ids the symbol inserts below use. */
    r->interner = sc_interner_create();
    if (r->interner == NULL) {
        return false;
    }
    r->types = sc_type_table_create();
    if (r->types == NULL) {
        return false;
    }
    r->symbols = sc_symbol_table_create();
    if (r->symbols == NULL) {
        return false;
    }
    /* The engine borrows a live scratch arena in BOTH modes: its
     * two stacks grow there even when every reduction folds. */
    if (sc_arena_init(&r->scratch, 0u, 0u) != SC_OK) {
        return false;
    }
    if (general) {
        if (sc_target_active() == NULL
            && sc_target_activate() != SC_OK) {
            return false;
        }
        r->target = sc_target_active();
        if (sc_spool_create(&r->spool, ex_str("build"),
                            ex_str("ex_test_fn"), 1u,
                            sc_target_fingerprint(r->target),
                            &r->scratch) != SC_OK) {
            return false;
        }
        if (sc_spool_set_target(r->spool, r->target) != SC_OK) {
            return false;
        }
        if (sc_regalloc_create(&r->alloc, r->spool, r->target,
                               &r->scratch) != SC_OK) {
            return false;
        }
        if (sc_selector_create(&r->sel, r->spool, r->alloc,
                               r->target, &r->scratch) != SC_OK) {
            return false;
        }
    }
    ex_typename_ctx.pp = r->pp;
    return true;
}

/*
 * Appends the FUNCTION_BEGIN structural record and creates the
 * engine in general mode. The spool fills the BEGIN record's aux
 * with the low 32 bits of the function identity (1 here), which
 * the record assertions check.
 */
static SC_ExprEngine *ex_engine_general(ExRun *r)
{
    SC_Instruction begin;

    begin.opcode = (uint16_t)SC_OP_FUNCTION_BEGIN;
    begin.operand_count = 0u;
    begin.flags = 0u;
    begin.aux = 0u;
    begin.label_id = 0u;
    begin.reserved = 0u;
    begin.operands[0].kind = (uint8_t)SC_OPERAND_NONE;
    begin.operands[1].kind = (uint8_t)SC_OPERAND_NONE;
    begin.operands[2].kind = (uint8_t)SC_OPERAND_NONE;
    if (sc_spool_append(r->spool, &begin) != SC_OK) {
        return NULL;
    }
    r->engine = sc_expr_create(r->pp, r->interner, r->types,
                               r->symbols, r->sel, r->spool,
                               &r->scratch);
    return r->engine;
}

/* Creates the engine in the constant only configuration. */
static SC_ExprEngine *ex_engine_const(ExRun *r)
{
    r->engine = sc_expr_create(r->pp, r->interner, r->types,
                               r->symbols, NULL, NULL, &r->scratch);
    return r->engine;
}

/* Appends FUNCTION_END, finalizes, and reads the whole record
 * stream back. A failed expression leaves partial records on the
 * spool by contract; finalize reports undefined labels as
 * SC_CORRUPT_DATA and the records stay readable. */
static void ex_collect_records(ExRun *r)
{
    SC_Instruction end;
    uint64_t total;
    uint64_t i;

    if (!r->general || r->spool == NULL) {
        return;
    }
    end.opcode = (uint16_t)SC_OP_FUNCTION_END;
    end.operand_count = 0u;
    end.flags = 0u;
    end.aux = 0u;
    end.label_id = 0u;
    end.reserved = 0u;
    end.operands[0].kind = (uint8_t)SC_OPERAND_NONE;
    end.operands[1].kind = (uint8_t)SC_OPERAND_NONE;
    end.operands[2].kind = (uint8_t)SC_OPERAND_NONE;
    (void)sc_spool_append(r->spool, &end);
    r->finalize_status = sc_spool_finalize(r->spool);
    total = sc_spool_count(r->spool);
    r->record_count = 0u;
    for (i = 0u; i < total; ++i) {
        SC_Instruction record;

        if (sc_spool_read(r->spool, i, &record) != SC_OK) {
            return;
        }
        if (r->record_count < EX_MAX_RECORDS) {
            r->records[r->record_count] = record;
            ++r->record_count;
        }
    }
}

/* Destroys everything in reverse creation order. The interner is
 * owned by the preprocessor once it started and is not destroyed
 * here directly (src/preprocessor.h contract). */
static void ex_run_end(ExRun *r)
{
    if (!r->live) {
        return;
    }
    r->live = false;
    sc_expr_destroy(r->engine);
    r->engine = NULL;
    if (r->general) {
        sc_selector_destroy(r->sel);
        sc_regalloc_destroy(r->alloc);
        sc_spool_destroy(r->spool);
        r->sel = NULL;
        r->alloc = NULL;
        r->spool = NULL;
    }
    sc_arena_destroy(&r->scratch);
    sc_symbol_table_destroy(r->symbols);
    sc_type_table_destroy(r->types);
    sc_pp_destroy(r->pp);
    sc_source_destroy(r->mgr);
    (void)sc_file_unlink(ex_str(EX_MAIN_PATH));
    ex_typename_ctx.pp = NULL;
}

/* Binds one ordinary namespace object symbol to a pull order
 * interner id (the engine resolves identifiers through exactly
 * these bindings). */
static bool ex_insert_object(ExRun *r, uint32_t name_id,
                             uint32_t type_id)
{
    SC_SymbolInsertStatus status;
    uint32_t index;

    return sc_symbol_insert(r->symbols, SC_NS_ORDINARY, name_id,
                            SC_SYMBOL_OBJECT, type_id,
                            SC_SYMBOL_FLAG_EXTERNAL_LINKAGE,
                            &status, &index) == SC_OK;
}

/* Interns "const int" in the run's table (id 16: the first row
 * after the 15 builtins) and returns it. */
static uint32_t ex_const_int_type(ExRun *r)
{
    uint32_t id = 0u;

    if (sc_type_qualified(r->types, SC_TYPE_ID_INT,
                          SC_TYPE_QUAL_CONST, &id) != SC_OK) {
        return 0u;
    }
    return id;
}

static void ex_snapshot_stats(ExRun *r)
{
    r->stat_folded = sc_expr_stat_folded(r->engine);
    r->stat_emitted = sc_expr_stat_emitted(r->engine);
    r->stat_expressions = sc_expr_stat_expressions(r->engine);
    r->stat_depth = sc_expr_stat_max_depth(r->engine);
}

static void ex_do_parse_constant(ExRun *r)
{
    r->const_result = sc_expr_parse_constant(r->engine);
    r->parse_status = r->const_result.status;
    ex_snapshot_stats(r);
}

static void ex_do_parse_assignment(ExRun *r)
{
    r->parse_status = sc_expr_parse_assignment(r->engine, &r->value);
    ex_snapshot_stats(r);
}

static void ex_do_parse_expression(ExRun *r)
{
    r->parse_status = sc_expr_parse_expression(r->engine, &r->value);
    ex_snapshot_stats(r);
}

/* True when the preprocessor now stands at end of file (the
 * recovery contract check). */
static bool ex_at_eof(ExRun *r)
{
    SC_Token token;

    if (sc_pp_next(r->pp, &token) != SC_OK) {
        return false;
    }
    return token.kind == SC_TOKEN_EOF;
}

static uint16_t ex_rec_opcode(const ExRun *r, size_t index)
{
    return r->records[index].opcode;
}

static const SC_Operand *ex_rec_operand(const ExRun *r, size_t index,
                                        size_t slot)
{
    return &r->records[index].operands[slot];
}

/* Index of the first record with the opcode at or after "from",
 * or SIZE_MAX when absent. */
static size_t ex_find_opcode(const ExRun *r, uint16_t opcode,
                             size_t from)
{
    size_t i;

    for (i = from; i < r->record_count; ++i) {
        if (r->records[i].opcode == opcode) {
            return i;
        }
    }
    return (size_t)-1;
}

/* Asserts one successful constant parse with the exact result
 * fields; "probed" documents the GCC agreement at the call site. */
static void ex_assert_const_ok(const ExRun *r, bool is_unsigned,
                               uint32_t type_id, uint64_t bits)
{
    SC_TEST_ASSERT_EQ_U64((uint64_t)r->const_result.status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(r->const_result.is_constant);
    SC_TEST_ASSERT(r->const_result.is_unsigned == is_unsigned);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r->const_result.type_id,
                          (uint64_t)type_id);
    SC_TEST_ASSERT_EQ_U64(r->const_result.bits, bits);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
}

/* Asserts one rejected constant parse: SC_ERROR, not constant,
 * and at least one error diagnostic this run. */
static void ex_assert_const_error(const ExRun *r)
{
    SC_TEST_ASSERT_EQ_U64((uint64_t)r->const_result.status,
                          (uint64_t)SC_ERROR);
    SC_TEST_ASSERT(!r->const_result.is_constant);
    SC_TEST_ASSERT(ex_diag_errors >= 1u);
}

/* ---------------------------------------------------------------- */
/* Group 1: constant expressions                                     */
/* ---------------------------------------------------------------- */

/*
 * Decimal, octal, hexadecimal, binary, and digit separator
 * forms fold to their values with type int (the first fit row).
 * Probed: gcc 14.2 -std=c23 -pedantic-errors accepts
 * _Generic(0123, int: 1, default: 0), 0b101010 == 42, and
 * 1'000'000 == 1000000.
 */
static void const_literal_radix_forms(void)
{
    static const struct {
        const char *source;
        uint64_t bits;
    } cases[] = {
        {"0\n", 0u},
        {"123\n", 123u},
        {"0123\n", 83u},
        {"0xFF\n", 255u},
        {"0b101010\n", 42u},
        {"1'000'000\n", 1000000u},
        {"0xFF'FF\n", 65535u},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_run_begin(&r, cases[i].source, false));
        SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
        ex_do_parse_constant(&r);
        ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                           cases[i].bits);
        ex_run_end(&r);
    }
}

/*
 * The u, L, and ULL suffix families and the largest u literal.
 * Probed: _Generic(123L, long: 1), _Generic(123ULL, unsigned
 * long long: 1), and _Generic(18446744073709551615u, unsigned
 * long: 1) all accepted.
 */
static void const_literal_suffix_typing(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "123u\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT, 123u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "123L\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_LONG, 123u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "18446744073709551615u\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG,
                       UINT64_C(0xffffffffffffffff));
    ex_run_end(&r);
}

/*
 * The C23 z suffix family: the lexer produces "1zu" as ONE
 * pp-number token (the pp-number grammar consumes the suffix
 * letters), and the constant layer types the size_t suffix
 * family as unsigned long (probed: gcc accepts
 * `int a[(sizeof(1zu)==8)?1:-1];` with 1zu of type unsigned
 * long; C23 gives the z suffix family the size_t type, which is
 * unsigned long on the LP64 model). The gap-era note about the
 * lexer splitting the token and gcc rejecting the suffix is
 * stale: both were repaired before the W5-F1 review cycle and
 * this test now pins the repaired typing.
 */
static void const_z_suffix_lexer_gap(void)
{
    ExRun r;

    /*
     * The lexer produces the pp-number "1zu" as one token (the
     * pp-number grammar consumes the suffix letters), and the
     * constant layer types the C23 size_t suffix family as
     * unsigned long (probed: gcc 14.2 -std=c23 -pedantic-errors
     * accepts `int a[(sizeof(1zu)==8)?1:-1];`).
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "1zu\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 1u);
    ex_run_end(&r);
}

/*
 * Unsigned long long literals report UNSIGNED (repaired in the
 * pre-F1 cycle): src/type.c packs the long long rank bit into
 * the record's aux field (SC_TYPE_AUX_RANK_LLONG, so the ULLONG
 * row stores sign code 1 OR rank bit 4), and the sign read in
 * src/expression_const.c sc_expr_type_unsigned goes through
 * SC_TYPE_AUX_SIGN_MASK, so the rank bit no longer masks the
 * sign. The 123ULL case of the suffix battery and the first fit
 * battery's 9223372036854775808ULL boundary live here. Probed:
 * _Generic(123ULL, unsigned long long: 1) and
 * _Generic(9223372036854775808ULL, unsigned long long: 1) are
 * accepted by gcc 14.2.
 */
static void const_ullong_sign_gap(void)
{
    ExRun r;

    /*
     * The C2 contract gap is FIXED: the sign is read through
     * SC_TYPE_AUX_SIGN_MASK (src/type.h aux packing), so an
     * unsigned long long literal reports unsigned again.
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "123ULL\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.const_result.status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(r.const_result.is_constant);
    SC_TEST_ASSERT(r.const_result.is_unsigned);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.const_result.type_id,
                          (uint64_t)SC_TYPE_ID_ULLONG);
    SC_TEST_ASSERT_EQ_U64(r.const_result.bits, 123u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "9223372036854775808ULL\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.const_result.status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(r.const_result.is_constant);
    SC_TEST_ASSERT(r.const_result.is_unsigned);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.const_result.type_id,
                          (uint64_t)SC_TYPE_ID_ULLONG);
    SC_TEST_ASSERT_EQ_U64(r.const_result.bits,
                          UINT64_C(0x8000000000000000));
    ex_run_end(&r);
}

/*
 * First fit boundaries on the LP64 model. Probed:
 * _Generic(2147483648, long: 1) accepted (decimal beyond int
 * takes long), and sizeof(0xFFFFFFFF) == 4 with
 * _Generic(0xFFFFFFFF, unsigned int: 1) accepted (a hex literal
 * that does not fit int takes unsigned int before long). The
 * ULL boundary lives in const_ullong_sign_gap (the signedness
 * seam).
 */
static void const_first_fit_boundaries(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "2147483647\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                       UINT64_C(0x7fffffff));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "2147483648\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_LONG,
                       UINT64_C(0x80000000));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "9223372036854775807\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_LONG,
                       UINT64_C(0x7fffffffffffffff));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "0xFFFFFFFF\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT,
                       UINT64_C(0xffffffff));
    ex_run_end(&r);
}

/*
 * Character constants: plain and escape forms are int values;
 * '\xFF' reads back negative under the signed plain char choice.
 * Probed: gcc 14.2 -std=c23 -pedantic-errors accepts
 * _Static_assert('\xff' == -1, ""). The stored bits follow the
 * descriptor convention in src/expression.h: a signed immediate
 * is stored sign extended to 64 bits.
 */
static void const_char_constants(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "'a'\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 97u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "'\\n'\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 10u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "'\\xFF'\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                       UINT64_C(0xffffffffffffffff));
    ex_run_end(&r);
}

/*
 * The bool keywords carry the C23 bool type. Probed:
 * _Generic(true, bool: 1, default: 0) accepted.
 */
static void const_bool_keywords(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "true\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_BOOL, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "false\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_BOOL, 0u);
    ex_run_end(&r);
}

/*
 * The flat precedence battery (no parentheses; see the group
 * close gap below): multiplicative over additive, additive over
 * shift, left associativity, and the bitwise chain. Probed:
 * _Static_assert(1<<2+3==32) (shift binds looser than additive),
 * 2*3%4==2, 10-3-2==5, and (7&3^1|2)==2 (bitwise AND, then XOR,
 * then OR: 7&3==3, 3^1==2, 2|2==2).
 */
static void const_precedence_flat(void)
{
    static const struct {
        const char *source;
        uint64_t bits;
    } cases[] = {
        {"1+2*3\n", 7u},
        {"1<<2+3\n", 32u},
        {"10-3-2\n", 5u},
        {"2*3%4\n", 2u},
        {"7&3^1|2\n", 2u},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_run_begin(&r, cases[i].source, false));
        SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
        ex_do_parse_constant(&r);
        ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                           cases[i].bits);
        SC_TEST_ASSERT(r.stat_folded >= 2u);
        ex_run_end(&r);
    }
}

/*
 * Unary operators: complement on unsigned masks to the type
 * width, complement on signed reads back negative through the
 * sign extended convention, double negation without parentheses
 * folds to the positive value, logical not compares against
 * zero, and the signed right shift is arithmetic. Probed:
 * _Generic(~0U, unsigned int: 1) accepted and
 * _Static_assert(-1>>1 == -1) accepted.
 */
static void const_unary_operators(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "~0U\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT,
                       UINT64_C(0xffffffff));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "~0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                       UINT64_C(0xffffffffffffffff));
    ex_run_end(&r);

    /* "- -5" avoids the broken parenthesized form "-(-5)"; the
     * unary chain also exercises the operator stack depth. */
    SC_TEST_ASSERT(ex_run_begin(&r, "- -5\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 5u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "- - - -1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_depth, 5u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "!0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "-1>>1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT,
                       UINT64_C(0xffffffffffffffff));
    ex_run_end(&r);
}

/*
 * Unsigned arithmetic wraps modulo the type width (C23 6.2.5):
 * negation and subtraction on unsigned int produce the two's
 * complement pattern with the unsigned flag set.
 */
static void const_unsigned_wrap(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "-1u\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT,
                       UINT64_C(0xffffffff));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "1u-2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT,
                       UINT64_C(0xffffffff));
    ex_run_end(&r);
}

/*
 * Comparisons fold to int 0 or 1, and the unsigned operand
 * converts the other side: 1u+2 has type unsigned int. Probed:
 * _Generic(1u+2, unsigned int: 1, default: 0) accepted and
 * _Static_assert(1<2==1) accepted.
 */
static void const_comparisons_unsigned(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "1<2==1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "2!=2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 0u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "2>=2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "1u+2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT, 3u);
    ex_run_end(&r);
}

/*
 * The sizeof and alignof TYPE forms through the registered
 * callback: sizeof(int) is 4, doubling it folds through the
 * trailing operand, sizeof(char*) is 8 (the pointer row interned
 * in this run's table), sizeof(long) is 8, and alignof(int) is
 * 4. The result type is unsigned long per C23. Probed:
 * sizeof(char*) == 8 accepted. See the file header for the
 * callback protocol: the forced id names the type the test
 * spelled, and the callback consumes through the ')'.
 */
static void const_sizeof_type_form(void)
{
    ExRun r;
    uint32_t pointer_id = 0u;

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(int)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_INT;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_expr_set_typename_parser(r.engine,
                                              ex_typename_callback,
                                              &ex_typename_ctx),
        (uint64_t)SC_OK);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_typename_ctx.calls, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "2*sizeof(int)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_INT;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 8u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(char*)\n", false));
    SC_TEST_ASSERT(sc_type_pointer(r.types, SC_TYPE_ID_CHAR,
                                   SC_TYPE_QUAL_NONE, &pointer_id)
                   == SC_OK);
    SC_TEST_ASSERT(pointer_id != 0u);
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = pointer_id;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_typename_ctx.calls, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(long)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_LONG;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 8u);
    ex_run_end(&r);
}

/* alignof takes the type form only; the same callback protocol
 * serves it and the result is the alignment of the row. */
static void const_alignof_type_form(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "alignof(int)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_INT;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_typename_ctx.calls, 1u);
    ex_run_end(&r);
}

/*
 * The unparenthesized sizeof expression forms parse the operand
 * unevaluated and use only its type: sizeof 1 and sizeof 'a' are
 * both 4 (the int row). Probed: sizeof('a') == 4 accepted. The
 * parenthesized expression form "sizeof(1)" is pinned by
 * const_gap_group_close (the group close repair made it
 * reachable).
 */
static void const_sizeof_unparenthesized(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof 1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof 'a'\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    ex_run_end(&r);
}

/*
 * The type form works in ANY operand position: after the
 * callback returns, the engine REFETCHES its lookahead (the
 * have_cur = false reset at the callback sites), so the token
 * after the ')' is examined normally. "sizeof(int)*2" therefore
 * folds to 8 (the trailing-operand restriction of the gap era is
 * gone); the test keeps its protocol pin name and asserts the
 * repaired folding. Probed: gcc 14.2 agrees (8).
 */
static void const_sizeof_trailing_protocol(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(int)*2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_INT;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    /* sizeof(int) == 4 and 4 * 2 == 8 (the C2 draft's expected 4
     * was an arithmetic slip; gcc 14.2 agrees: 8). */
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 8u);
    ex_run_end(&r);
}

/*
 * Groups close correctly around any subexpression: a ')'
 * reduces everything above the innermost GROUP marker before
 * popping it, so "(1)", "((1))", and parenthesized operators
 * all fold (the operator cases are pinned by
 * const_gap_group_close).
 */
static void const_groups_single_primary(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "(1)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "((1))\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);
}

/* An undeclared identifier is rejected (no symbol is bound to
 * its pull order id in this run). */
static void const_negative_undeclared(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "x+1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("undeclared identifier"));
    ex_run_end(&r);
}

/*
 * The constant restriction negatives: the comma operator, a
 * postfix call (a literal followed by '(' reaches the function
 * call diagnostic without needing a function symbol), and an
 * assignment are all diagnosed as not allowed in a constant
 * expression.
 */
static void const_negative_comma_call_assign(void)
{
    ExRun r;

    /*
     * A depth zero comma ENDS the constant expression: the caller
     * owns the token (the static_assert message separator and the
     * initializer lists depend on the stop; probed: in
     * `int a[1+2,3];` gcc reports the misplaced comma itself, not
     * a constant expression error). The value is the expression
     * before the comma.
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "1+2,3\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 3u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "1(2)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("function call"));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "1=2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("assignment"));
    ex_run_end(&r);
}

/* Increment and decrement are diagnosed in a constant context in
 * both the prefix and the postfix spelling. */
static void const_negative_incdec(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "1++\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("increment"));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "++1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("increment"));
    ex_run_end(&r);
}

/*
 * Undefined behavior in a constant context is diagnosed and the
 * expression is rejected: division and remainder by zero, shift
 * counts at or beyond the width and negative counts, and signed
 * overflow. Probed: gcc 14.2 rejects int x[9223372036854775807+1]
 * (integer overflow) and int x[1<<64] (shift count), and it
 * rejects int x[(1/0)&&0] (the left operand of && is evaluated,
 * so its division by zero makes the expression non constant).
 */
static void const_negative_fold_ub(void)
{
    static const struct {
        const char *source;
        const char *needle;
    } cases[] = {
        {"1/0\n", "division by zero"},
        {"1%0\n", "division by zero"},
        {"1<<64\n", "shift count"},
        {"1<<-1\n", "shift count"},
        {"9223372036854775807+1\n", "overflow"},
        /* Overflow at the RESULT width, not the int64 width: both
         * operands are int, the sum fits int64 but not int, and
         * the fold must diagnose instead of silently masking to
         * the int width (the W5-F1 blocker). Probed: gcc rejects
         * int a[2000000000+2000000000] with an integer overflow
         * diagnostic. */
        {"2000000000+2000000000\n", "overflow"},
        {"2000000000*2\n", "overflow"},
        {"-2000000000-2000000000\n", "overflow"},
        {"(1/0)&&0\n", "division by zero"},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_run_begin(&r, cases[i].source, false));
        SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
        ex_do_parse_constant(&r);
        ex_assert_const_error(&r);
        SC_TEST_ASSERT(ex_message_contains(cases[i].needle));
        ex_run_end(&r);
    }
}

/*
 * Literal forms outside the integer profile are named, never
 * silently approximated: a floating constant, a string literal,
 * nullptr, a multi character constant, and literals too large
 * for every type in their set.
 */
static void const_negative_literals_unsupported(void)
{
    static const struct {
        const char *source;
        const char *needle;
    } cases[] = {
        {"1.5\n", "floating"},
        {"\"s\"\n", "string"},
        {"nullptr\n", "nullptr"},
        /* The preprocessor diagnoses the multi character form
         * first; the engine then reports the missing expression,
         * which is the last captured message. */
        {"'ab'\n", "expected an expression"},
        {"0xFFFFFFFFFFFFFFFFF\n", "too large"},
        {"18446744073709551616\n", "too large"},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_run_begin(&r, cases[i].source, false));
        SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
        ex_do_parse_constant(&r);
        ex_assert_const_error(&r);
        SC_TEST_ASSERT(ex_message_contains(cases[i].needle));
        ex_run_end(&r);
    }
}

/*
 * A LIVE right operand of a decided short circuit operator is
 * evaluated, so its undefined behavior is diagnosed: 1&&1/0 and
 * 0||1/0 both report the division. This is the non suppression
 * side of the short circuit rule (the suppression side is pinned
 * by const_gap_dead_branch_suppression).
 */
static void const_negative_live_shortcircuit_arm(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "1&&1/0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("division by zero"));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "0||1/0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("division by zero"));
    ex_run_end(&r);
}

/*
 * W5-C2 CONTRACT GAP (engine): the dead right operand of a
 * decided short circuit operator IS suppressed (the fold's
 * division diagnostic is swallowed; exactly one diagnostic
 * remains and it is not the division), but the reduction then
 * loses its result: reduce_one returns reduce_shortcircuit's
 * status directly and bypasses the shared operand push
 * (src/expression.c lines 1284 to 1292 against line 1525), so
 * the parse ends with "malformed expression" instead of the
 * folded constant. Probed: gcc 14.2 accepts
 * _Static_assert((0&&(1/0))==0, "") with no division diagnostic.
 * FLIP when the push is repaired: expect SC_OK, bits 0 for
 * "0&&1/0" and bits 1 for "1||1/0", with zero diagnostics.
 */
static void const_gap_dead_branch_suppression(void)
{
    ExRun r;

    /*
     * The push is repaired (the reduce_one fallthrough): the
     * decided short circuit folds with the dead branch suppressed
     * and ZERO diagnostics, matching the probe (gcc 14.2 accepts
     * _Static_assert(0&&1/0, "") reporting only the failed
     * assertion, no division error).
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "0&&1/0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 0u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "1||1/0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 1u);
    ex_run_end(&r);
}

/*
 * REPAIRED (the W5-F1 review blocker): the conditional operator
 * folds with the untaken arm suppressed. The COND_MID reducer
 * reads the COND entry at ops_count - 2u (the COND_MID entry
 * itself is still on the operator stack; the caller pops it
 * after the reduction), so "1?2:3" folds to the constant 2 with
 * ZERO diagnostics, and the dead arm forms swallow the fold's
 * undefined behavior diagnostics through the dead branch
 * window. Probed: gcc 14.2 accepts int x[1?2:1/0] and
 * int x[0?1/0:2] (the untaken arm is suppressed) and
 * _Static_assert(1?2:3, "") — all three sources fold to 2.
 */
static void const_gap_conditional_operator(void)
{
    static const char *const sources[] = {
        "1?2:3\n", "1?2:1/0\n", "0?1/0:2\n",
    };
    size_t i;

    for (i = 0u; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_run_begin(&r, sources[i], false));
        SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
        ex_do_parse_constant(&r);
        ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 2u);
        ex_run_end(&r);
    }
}

/*
 * REPAIRED (the group close): a ')' reduces everything above
 * the innermost GROUP marker before popping it, so every
 * parenthesized subexpression with an operator inside folds
 * and emits correctly: 9 for "(1+2)*3", 5 for "-(-5)", unsigned
 * 3 for "(1u+2)". The sizeof(expr) form "sizeof(1)" works the
 * same way (4, unsigned long per the C23 size_t result type).
 * Probed: gcc 14.2 agrees with every value below.
 */
static void const_gap_group_close(void)
{
    ExRun r;

    /*
     * The close is repaired (the ')' reduces everything above the
     * group marker first): parenthesized subexpressions with
     * operators inside fold correctly. Probed: gcc 14.2 agrees
     * with every value below.
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "(1+2)*3\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 9u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "-(-5)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 5u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "(1u+2)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_UINT, 3u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(1)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    /* sizeof yields size_t: unsigned (the C2 draft's signed
     * expectation was wrong; probed: _Generic(sizeof(1),
     * unsigned long: 1, default: 0) is accepted by gcc 14.2). */
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    ex_run_end(&r);
}

/*
 * REPAIRED (the cast path): the cast versus group decision
 * consumes the '(' first and runs the type start test on the
 * NEXT token, so casts are REACHABLE and the callback protocol
 * of the file header serves them: "(long)1" folds to the value 1
 * of type long, and the callback was actually invoked.
 */
static void const_gap_cast_unreachable(void)
{
    ExRun r;

    /*
     * The cast path is repaired (the '(' consumes, the type start
     * test sees the next token, and the callback runs): the cast
     * folds to the value 1 of type long, and the callback was
     * actually invoked.
     */
    SC_TEST_ASSERT(ex_run_begin(&r, "(long)1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_LONG;
    ex_typename_ctx.calls = 0u;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_LONG, 1u);
    SC_TEST_ASSERT(ex_typename_ctx.calls >= 1u);
    ex_run_end(&r);
}

/*
 * The general entries on a constant only engine degrade to the
 * constant path per the header: sc_expr_parse_assignment folds
 * "1+2" to the immediate 3, and a second parse on the drained
 * stream reports the expected expression. This run uses ONE
 * engine for two parses (the counters accumulate across them).
 */
static void const_entry_assignment_constant_only(void)
{
    ExRun r;
    uint32_t errors_before;

    SC_TEST_ASSERT(ex_run_begin(&r, "1+2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 3u);
    errors_before = ex_diag_errors;
    ex_do_parse_expression(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_ERROR);
    SC_TEST_ASSERT(ex_diag_errors == errors_before + 1u);
    SC_TEST_ASSERT(ex_message_contains("expected an expression"));
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_expressions, 2u);
    ex_run_end(&r);
}

/*
 * Engine lifecycle contract: NULL preprocessor, interner, type
 * table, symbol table, or scratch is rejected with NULL; the
 * selector and the spool must arrive as a pair; the accessors
 * tolerate NULL; destroy accepts NULL and repeats; a create
 * while live reinitializes the same singleton and zeroes the
 * counters (the interner pattern).
 */
static void engine_lifecycle_contract(void)
{
    ExRun r;
    SC_ExprEngine *engine = NULL;

    SC_TEST_ASSERT(ex_run_begin(&r, "1\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.const_result.status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(r.stat_expressions >= 1u);

    engine = sc_expr_create(NULL, r.interner, r.types, r.symbols,
                            NULL, NULL, &r.scratch);
    SC_TEST_ASSERT(engine == NULL);
    engine = sc_expr_create(r.pp, NULL, r.types, r.symbols, NULL,
                            NULL, &r.scratch);
    SC_TEST_ASSERT(engine == NULL);
    engine = sc_expr_create(r.pp, r.interner, NULL, r.symbols,
                            NULL, NULL, &r.scratch);
    SC_TEST_ASSERT(engine == NULL);
    engine = sc_expr_create(r.pp, r.interner, r.types, NULL, NULL,
                            NULL, &r.scratch);
    SC_TEST_ASSERT(engine == NULL);
    engine = sc_expr_create(r.pp, r.interner, r.types, r.symbols,
                            NULL, NULL, NULL);
    SC_TEST_ASSERT(engine == NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_expr_set_typename_parser(NULL,
                                              ex_typename_callback,
                                              &ex_typename_ctx),
        (uint64_t)SC_INVALID_ARGUMENT);

    /* Create while live reinitializes: the same address, the
     * counters back at zero. */
    engine = sc_expr_create(r.pp, r.interner, r.types, r.symbols,
                            NULL, NULL, &r.scratch);
    SC_TEST_ASSERT(engine == r.engine);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_folded(engine), 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_emitted(engine),
                          0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_expr_stat_expressions(engine), 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_max_depth(engine),
                          0u);
    ex_run_end(&r);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_folded(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_emitted(NULL),
                          0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_expressions(NULL),
                          0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_expr_stat_max_depth(NULL),
                          0u);
    sc_expr_destroy(NULL);
}

/* ---------------------------------------------------------------- */
/* Group 2: general mode over the selector, allocator, and spool      */
/* ---------------------------------------------------------------- */

/* The standard three symbol general run: x is pull order id 1
 * and y is id 2, both int objects. */
static bool ex_begin_general_xy(ExRun *r, const char *source)
{
    if (!ex_run_begin(r, source, true)) {
        return false;
    }
    if (!ex_insert_object(r, 1u, SC_TYPE_ID_INT)
        || !ex_insert_object(r, 2u, SC_TYPE_ID_INT)) {
        return false;
    }
    return ex_engine_general(r) != NULL;
}

/*
 * x+y: the record stream is [FUNCTION_BEGIN, MOV EAX,[x],
 * MOV ECX,[y], ADD EAX,ECX, FUNCTION_END]. The loads are
 * register destinations from memory sources with the RIP flag
 * and the symbol index plus one encoding; the first allocation
 * is the first member of the width 4 register class (the class
 * for the operand width, derived from the description, not
 * hard coded), the second load avoids the live first register,
 * and the two may coexist. The BEGIN record carries the low 32
 * bits of the function identity in aux (the spool fills it).
 */
static void general_add_records(void)
{
    ExRun r;
    uint32_t class_id;
    uint16_t cursor = 0u;
    SC_ResourceId first_member;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x+y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 5u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, 0u),
        (uint64_t)SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[0].aux, 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, 4u),
        (uint64_t)SC_OP_FUNCTION_END);

    /* The first load: MOV reg <- [x] with the derived first
     * class member for width 4. */
    class_id = sc_target_class_for_width(r.target, 4u);
    SC_TEST_ASSERT(class_id != UINT32_MAX);
    first_member = sc_target_class_next_member(r.target, class_id,
                                               &cursor);
    SC_TEST_ASSERT(first_member != SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_operand(&r, 1u, 0u)->width,
                          4u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->reg,
        (uint64_t)first_member);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->width, 4u);
    SC_TEST_ASSERT((ex_rec_operand(&r, 1u, 1u)->flags
                    & SC_OPERAND_MEM_RIP) != 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->value.memory.symbol_id,
        1u);

    /* The second load names y (symbol index 1 plus one) and
     * avoids the live first register. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 0u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    SC_TEST_ASSERT(ex_rec_operand(&r, 2u, 0u)->reg
                   != ex_rec_operand(&r, 1u, 0u)->reg);
    SC_TEST_ASSERT(!sc_target_resources_conflict(
        r.target,
        (SC_ResourceId)ex_rec_operand(&r, 1u, 0u)->reg,
        (SC_ResourceId)ex_rec_operand(&r, 2u, 0u)->reg));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->value.memory.symbol_id,
        2u);

    /* The add consumes both registers into the first. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 3u, 0u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 3u, 1u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 3u, 0u)->reg,
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->reg);

    /* The parse result is register resident with the int type. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->reg);
    ex_run_end(&r);
}

/*
 * The flat binary operators x-y, x&y, x|y, and x^y each emit two
 * loads and one operation record with the matching target
 * opcode.
 */
static void general_flat_binary_records(void)
{
    static const struct {
        const char *source;
        uint16_t opcode;
    } cases[] = {
        {"x-y\n", (uint16_t)SC_OP_SUB},
        {"x&y\n", (uint16_t)SC_OP_AND},
        {"x|y\n", (uint16_t)SC_OP_OR},
        {"x^y\n", (uint16_t)SC_OP_XOR},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ExRun r;

        SC_TEST_ASSERT(ex_begin_general_xy(&r, cases[i].source));
        ex_do_parse_assignment(&r);
        SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                              (uint64_t)SC_OK);
        ex_collect_records(&r);
        SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 5u);
        SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                              (uint64_t)SC_OP_MOV);
        SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                              (uint64_t)SC_OP_MOV);
        SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                              (uint64_t)cases[i].opcode);
        SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                              (uint64_t)SC_OK);
        ex_run_end(&r);
    }
}

/*
 * Mixed folding and emission: x*y+2 emits the IMUL record and an
 * ADD with the immediate 2, and x+2*3 folds the constant part
 * (one folded reduction, two emitted records: the load and the
 * ADD with the immediate 6).
 */
static void general_mul_fold_records(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x*y+2\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_IMUL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 1u)->value.immediate, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x+2*3\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->value.immediate, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_folded, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_emitted, 2u);
    ex_run_end(&r);
}

/*
 * A three operand chain: x+y+z loads x and y, adds, then the
 * load of z (pull order id 3, symbol index 2 plus one) must
 * avoid the live addition result register and takes the register
 * the first add released (the deterministic lowest free
 * candidate), and the second add consumes it.
 */
static void general_chain_allocation(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "x+y+z\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 2u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 3u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 1u)->value.memory.symbol_id,
        3u);
    /* The z load avoids the live add result... */
    SC_TEST_ASSERT(ex_rec_operand(&r, 4u, 0u)->reg
                   != ex_rec_operand(&r, 3u, 0u)->reg);
    /* ...and reuses the register freed by the first add. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->reg,
        (uint64_t)ex_rec_operand(&r, 2u, 0u)->reg);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_ADD);
    ex_run_end(&r);
}

/*
 * The division recipe: x/y materializes the dividend in the AX
 * family view (the self move), sign extends with CDQ (the width
 * 4 form; a width 8 divide takes CQO), and divides with IDIV;
 * the result value stays in the AX family view.
 */
static void general_div_recipe(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x/y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 3u, 0u)->reg,
        (uint64_t)sc_target_family_view_width(r.target, SC_RES_RAX,
                                               4u));
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_CDQ);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_IDIV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 5u, 0u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.u.scalar,
                          (uint64_t)sc_target_family_view_width(
                              r.target, SC_RES_RAX, 4u));
    ex_run_end(&r);
}

/*
 * The remainder recipe: x%3 materializes the constant divisor
 * into a register, runs the same AX and CDQ preparation, and the
 * result value arrives in the DX family view.
 */
static void general_mod_recipe(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x%3\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->value.immediate, 3u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_CDQ);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_IDIV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.u.scalar,
                          (uint64_t)sc_target_family_view_width(
                              r.target, SC_RES_RDX, 4u));
    ex_run_end(&r);
}

/*
 * The variable shift recipe materializes the count into the CL
 * family view through a one byte register move and then shifts
 * with that byte operand: x<<y takes SHL and x>>y takes SAR
 * (the left operand is a signed int, so the right shift is
 * arithmetic per the recorded choice).
 */
static void general_variable_shift_recipe(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x<<y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->width, 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->reg,
        (uint64_t)sc_target_family_view_width(r.target, SC_RES_RCX,
                                               1u));
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_SHL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 5u, 1u)->reg,
        (uint64_t)sc_target_family_view_width(r.target, SC_RES_RCX,
                                               1u));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x>>y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_SAR);
    ex_run_end(&r);
}

/* An immediate count needs no CL materialization: x<<2 is one
 * load and one SHL with the immediate 2. */
static void general_immediate_shift_recipe(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x<<2\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_SHL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->value.immediate, 2u);
    ex_run_end(&r);
}

/*
 * The comparison recipes: CMP, then SETcc writing the one byte
 * view of the result family with the condition in aux, then
 * MOVZX widening it. The signed less comparison takes the L
 * condition, less or equal takes LE, equality against an
 * immediate takes E, and logical not reuses the equality shape.
 */
static void general_compare_recipes(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x<y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 7u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_SETCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[4].aux,
                          (uint64_t)SC_COND_X86_64_L);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->width, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_MOVZX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 5u, 1u)->width, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x<=y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[4].aux,
                          (uint64_t)SC_COND_X86_64_LE);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x==0\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->value.immediate, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[3].aux,
                          (uint64_t)SC_COND_X86_64_E);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "!x\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[3].aux,
                          (uint64_t)SC_COND_X86_64_E);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_MOVZX);
    ex_run_end(&r);
}

/*
 * Narrow object loads extend on load per the recorded signed
 * plain char choice: an unsigned char object zero extends with
 * MOVZX at access width 1, a plain char object sign extends
 * with MOVSX at width 1, and a short object sign extends at
 * width 2. These cover the narrowing and rewidening semantics
 * the cast forms were meant to exercise (the cast path gap is
 * pinned separately).
 */
static void general_narrow_load_records(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "u+0\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_UCHAR));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOVZX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->width, 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->width, 4u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "c+0\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_CHAR));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOVSX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->width, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "s+0\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_SHORT));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOVSX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->width, 2u);
    ex_run_end(&r);
}

/*
 * The store shapes: "x=y" loads y and stores the register into
 * x's memory operand, and "x=1" stores the immediate directly.
 * The value DESCRIPTOR of the assignment is the STORED value
 * (C23 6.5.16): the STORE emission produces no selector result
 * descriptor, so store_lvalue publishes the converted value —
 * y's register for "x=y" and the immediate for "x=1", both with
 * the lvalue's type (the W5-C2 gap 6, repaired in W5-F1).
 */
static void general_store_records(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x=y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->value.memory.symbol_id,
        2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 0u)->value.memory.symbol_id,
        1u);
    SC_TEST_ASSERT((ex_rec_operand(&r, 2u, 0u)->flags
                    & SC_OPERAND_MEM_RIP) != 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 1u)->kind,
        (uint64_t)SC_OPERAND_REGISTER);
    /* The assignment evaluates to the stored value: y's
     * register, retyped to x's int. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->reg);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x=1\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 3u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 1u, 1u)->value.immediate, 1u);
    /* The immediate assignment evaluates to the immediate. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 1u);
    ex_run_end(&r);
}

/*
 * Compound assignment and the increment forms: "x+=y" loads
 * both, adds, and stores back; "x++" and "++x" load, add the
 * immediate one, and store back. The increment VALUE semantics
 * are the repaired W5-F1 behavior: the loaded old value stays
 * in the live set across the ADD and the STORE (the allocator
 * spills it, the extra MOV store below), and the POSTFIX result
 * reads the pre-increment value back while the PREFIX result is
 * the stored new value — both with the object's type.
 */
static void general_compound_and_incdec_records(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x+=y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->value.memory.symbol_id,
        1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x++\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    /* BEGIN, the load, the spill of the held old value, the
     * ADD, the store back, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 2u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 3u, 1u)->value.immediate, 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->value.memory.symbol_id,
        1u);
    /* The postfix result is the OLD value: it never lives in
     * the register the ADD clobbered (here the allocator spilled
     * it, so the result is the spill slot). */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    if (r.value.kind == (uint8_t)SC_LOC_REGISTER) {
        SC_TEST_ASSERT(r.value.u.scalar
                       != (uint64_t)ex_rec_operand(&r, 3u, 0u)
                              ->reg);
    }
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "++x\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 6u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    /* The prefix result is the NEW value: the register the ADD
     * produced and the store stored. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, 3u, 0u)->reg);
    ex_run_end(&r);
}

/*
 * Groups around a single primary work in general mode ("(x)+1"
 * emits the load and the add), a bare "(x)" yields the object's
 * lvalue descriptor with no emission, and the comma operator
 * joins assignment expressions in sc_expr_parse_expression: the
 * left arm's records stay, the result is the rightmost value
 * (the z lvalue), and sc_expr_parse_assignment stops at the
 * comma instead.
 */
static void general_group_and_comma(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "(x)+1\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_ADD);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "(x)\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_MEMORY);
    SC_TEST_ASSERT((r.value.flags & SC_VALUE_LVALUE) != 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "x+y,z\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 2u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 3u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_expression(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 5u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    /* The rightmost operand is the value: z's lvalue. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_MEMORY);
    SC_TEST_ASSERT((r.value.flags & SC_VALUE_LVALUE) != 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    ex_run_end(&r);

    /* The assignment entry stops at the caller's comma. */
    SC_TEST_ASSERT(ex_run_begin(&r, "x+y,z\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 2u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 5u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    ex_run_end(&r);
}

/*
 * The sizeof TYPE form in general mode produces the immediate
 * directly from the type record through the same callback
 * protocol: no records between the delimiters, no emitted
 * reduction, and no folded reduction either (the value is
 * constructed by the parser from the record's size, not folded
 * by the constant layer), with the immediate result.
 */
static void general_sizeof_records(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "sizeof(int)\n"));
    ex_typename_ctx.forced_id = SC_TYPE_ID_INT;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_typename_ctx.calls, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_folded, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_emitted, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    ex_run_end(&r);
}

/*
 * Without a registered callback the type forms of sizeof and
 * alignof are diagnosed as unsupported per the header contract
 * ("the expression forms of sizeof still work": the
 * parenthesized expression form is pinned by
 * const_gap_group_close and the unparenthesized forms by
 * const_sizeof_unparenthesized; the group close repair made
 * every form reachable, so the diagnosis here is exactly the
 * missing callback surface).
 */
static void general_typename_absent_diagnosed(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x=sizeof(int)\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_ERROR);
    SC_TEST_ASSERT(ex_diag_errors >= 1u);
    SC_TEST_ASSERT(ex_message_contains("sizeof of a type name"));
    ex_run_end(&r);
}

/*
 * An undeclared identifier in general mode latches SC_ERROR with
 * the diagnostic, the partial records stay on the spool (the
 * caller discards them at its own boundary per the header), and
 * the recovery leaves the preprocessor at the expression's end:
 * the next pull is end of file. z is the third identifier in
 * pull order, and only the first two ids carry symbols.
 */
static void general_undeclared_recovery(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "x+y+z\n", true));
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_insert_object(&r, 2u, SC_TYPE_ID_INT));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_ERROR);
    SC_TEST_ASSERT(ex_diag_errors >= 1u);
    SC_TEST_ASSERT(ex_message_contains("undeclared identifier"));
    ex_collect_records(&r);
    /* BEGIN, the two loads, the add, END: the partial state. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 5u);
    SC_TEST_ASSERT(ex_at_eof(&r));
    ex_run_end(&r);
}

/*
 * Assignment to a const qualified object is diagnosed: the
 * symbol carries the "const int" row interned in this run's
 * table, the lvalue check rejects the store before any emission,
 * and the spool holds only the structural delimiters.
 */
static void general_const_qualified_store(void)
{
    ExRun r;
    uint32_t const_int;

    SC_TEST_ASSERT(ex_run_begin(&r, "c=1\n", true));
    const_int = ex_const_int_type(&r);
    SC_TEST_ASSERT(const_int != 0u);
    SC_TEST_ASSERT(ex_insert_object(&r, 1u, const_int));
    SC_TEST_ASSERT(ex_engine_general(&r) != NULL);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_ERROR);
    SC_TEST_ASSERT(ex_diag_errors >= 1u);
    SC_TEST_ASSERT(ex_message_contains("read only"));
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    ex_run_end(&r);
}

/*
 * The statistics contract: expressions counts one parse, the
 * emitted counter counts the selector emissions of the run, the
 * folded counter counts the folded reductions, and max depth
 * records the deepest stack (the arena growth evidence).
 */
static void general_counters(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x+y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_expressions, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_folded, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_emitted, 3u);
    SC_TEST_ASSERT(r.stat_depth >= 2u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "1+2\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_folded, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_emitted, 0u);
    ex_run_end(&r);
}

/*
 * REPAIRED (the W5-F1 short circuit blocker): a short circuit
 * operator over a register condition parses, emits the branch
 * sequence, and returns a register result. The lowering for
 * "x&&y": compare x against zero and branch to the false
 * result label (E), compare y against zero and branch to the
 * same label, materialize 1, jump the end label, define the
 * false label, merge 0 into the result register, define the end
 * label — cmp, jcc, cmp, jcc, materialize, jmp, label, merge,
 * label, with both labels defined (finalize SC_OK). The x||1
 * form folds the constant right into the branch decision: the
 * nonzero right satisfies ||, so the left-failed fall-through
 * jumps to the true-result label (NE branch target): cmp, jcc
 * (NE), jmp to the true-result label, materialize 0, jmp,
 * label, merge 1, label. (A zero right operand is the dual
 * with NO jump: the fall-through materializes the result 0
 * directly; a jmp to the merge label there would pin a stream
 * evaluating x||0 to 1 for every x.)
 */
static void general_gap_shortcircuit(void)
{
    ExRun r;
    size_t jcc;
    size_t jcc2;
    size_t materialize;
    size_t jmp_end;
    size_t label_false;
    size_t merge;
    size_t label_end;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x&&y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    /* BEGIN, cmp, jcc, cmp, jcc, materialize, jmp, label,
     * merge, label, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 11u);
    jcc = ex_find_opcode(&r, (uint16_t)SC_OP_JCC, 0u);
    SC_TEST_ASSERT(jcc == 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[jcc].aux,
                          (uint64_t)SC_COND_X86_64_E);
    SC_TEST_ASSERT(ex_find_opcode(&r, (uint16_t)SC_OP_CMP, 0u)
                   == 1u);
    SC_TEST_ASSERT(ex_find_opcode(&r, (uint16_t)SC_OP_CMP,
                                  jcc + 1u)
                   == 3u);
    jcc2 = ex_find_opcode(&r, (uint16_t)SC_OP_JCC, jcc + 1u);
    SC_TEST_ASSERT(jcc2 == 4u);
    /* Both branches target one label: the false result path. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[jcc].label_id,
                          (uint64_t)r.records[jcc2].label_id);
    materialize = 5u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, materialize),
        (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, materialize, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, materialize, 1u)
            ->value.immediate,
        1u);
    jmp_end = 6u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, jmp_end),
        (uint64_t)SC_OP_JMP);
    label_false = 7u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, label_false),
        (uint64_t)SC_OP_LABEL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.records[label_false].label_id,
        (uint64_t)r.records[jcc].label_id);
    merge = 8u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, merge),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 1u)->value.immediate,
        0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 0u)->reg,
        (uint64_t)ex_rec_operand(&r, materialize, 0u)->reg);
    label_end = 9u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, label_end),
        (uint64_t)SC_OP_LABEL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.records[label_end].label_id,
        (uint64_t)r.records[jmp_end].label_id);
    /* The result is the merged register of type int. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, materialize, 0u)->reg);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x||1\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    /* BEGIN, cmp, jcc, jmp (constant right), materialize 0,
     * jmp, label, merge 1, label, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 10u);
    jcc = ex_find_opcode(&r, (uint16_t)SC_OP_JCC, 0u);
    SC_TEST_ASSERT(jcc == 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[jcc].aux,
                          (uint64_t)SC_COND_X86_64_NE);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_JMP);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[3].label_id,
                          (uint64_t)r.records[jcc].label_id);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 1u)->value.immediate,
        0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 7u, 1u)->value.immediate,
        1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    ex_run_end(&r);
}

/*
 * REPAIRED (the W5-F1 conditional blocker): the conditional
 * operator in general mode emits the documented lowering and
 * returns the arm type on the result. For "x?y:2": compare x
 * against zero and branch to the false label (E), load the true
 * arm y into the held result register, jump the end label,
 * define the false label, merge the immediate false arm into
 * the result register, define the end label — cmp, jcc, load,
 * jmp, label, merge, label, with BOTH labels defined (finalize
 * SC_OK).
 */
static void general_gap_conditional(void)
{
    ExRun r;
    size_t jcc;
    size_t load;
    size_t jmp;
    size_t label_false;
    size_t merge;
    size_t label_end;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x?y:2\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    /* BEGIN, cmp, jcc, load y, jmp, label, merge, label, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 9u);
    SC_TEST_ASSERT(ex_find_opcode(&r, (uint16_t)SC_OP_CMP, 0u)
                   == 1u);
    jcc = 2u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, jcc),
        (uint64_t)SC_OP_JCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.records[jcc].aux,
                          (uint64_t)SC_COND_X86_64_E);
    load = 3u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, load),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, load, 1u)->kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, load, 1u)->value.memory.symbol_id,
        2u);
    jmp = 4u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, jmp),
                          (uint64_t)SC_OP_JMP);
    label_false = 5u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, label_false),
        (uint64_t)SC_OP_LABEL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.records[label_false].label_id,
        (uint64_t)r.records[jcc].label_id);
    merge = 6u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, merge),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 1u)->kind,
        (uint64_t)SC_OPERAND_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 1u)->value.immediate,
        2u);
    /* The merge lands in the held true arm register. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, merge, 0u)->reg,
        (uint64_t)ex_rec_operand(&r, load, 0u)->reg);
    label_end = 7u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_opcode(&r, label_end),
        (uint64_t)SC_OP_LABEL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.records[label_end].label_id,
        (uint64_t)r.records[jmp].label_id);
    /* The result is the merged register with the arm type. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, load, 0u)->reg);
    ex_run_end(&r);
}

/*
 * REPAIRED (the cast path, see const_gap_cast_unreachable):
 * "(long)x" loads x at width 4 and widens to 8 through the
 * MOVSX selected MOVE, and the callback was invoked. The record
 * count keeps FUNCTION_BEGIN/END plus the load plus the
 * widening move.
 */
static void general_gap_cast(void)
{
    ExRun r;

    /*
     * The cast path is repaired (the decision looks past the
     * '(' and the callback runs): "(long)x" loads x at width 4
     * and widens to 8 through the MOVSX selected MOVE; the
     * callback was invoked. The record count keeps FUNCTION_
     * BEGIN/END plus the load plus the widening move.
     */
    SC_TEST_ASSERT(ex_begin_general_xy(&r, "(long)x\n"));
    ex_typename_ctx.forced_id = SC_TYPE_ID_LONG;
    ex_typename_ctx.calls = 0u;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    SC_TEST_ASSERT(ex_typename_ctx.calls >= 1u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 4u);
    ex_run_end(&r);
}

/*
 * Nested suppression windows in GENERAL mode (the W5-F1 major):
 * the emission suppression of a sizeof operand and a dead branch
 * is saved and restored per window, so nesting composes and no
 * part of an unevaluated operand ever emits. Each source below
 * would emit records under the gap era mode resets (a dead arm
 * inside a sizeof operand, a sizeof inside a sizeof operand, a
 * sizeof inside a dead arm); all three must leave the spool with
 * only the structural delimiters and fold to the immediate.
 */
static void general_suppress_nesting_windows(void)
{
    ExRun r;

    /* A dead arm inside a sizeof operand: the taken arm's x+1 is
     * still inside the UNEVALUATED operand (mode 1 restored at
     * the conditional's ':'), so nothing loads. */
    SC_TEST_ASSERT(ex_begin_general_xy(&r,
                                       "sizeof(0?1/0:x+1)\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    ex_run_end(&r);

    /* sizeof inside a sizeof operand: the inner SIZEOF_T reduce
     * restores the outer operand's mode 1, so the trailing +y is
     * suppressed and the operand's type is all that remains
     * (ulong, size 8). */
    SC_TEST_ASSERT(ex_begin_general_xy(&r,
                                       "sizeof(sizeof(x)+y)\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 8u);
    ex_run_end(&r);

    /* sizeof inside a dead arm: the SIZEOF_T reduce restores the
     * dead branch's mode 2, so the trailing +z stays dead and
     * the whole right operand is type only (&& folds to 0). */
    SC_TEST_ASSERT(ex_begin_general_xy(&r,
                                       "0&&sizeof(y)+z\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_IMMEDIATE);
    SC_TEST_ASSERT_EQ_U64(r.value.u.scalar, 0u);
    ex_run_end(&r);
}

/*
 * STACK LIFETIME PIN (the W5-R5 finding): the engine's stacks
 * live inside the per expression scratch mark, and the rewind at
 * the end of every parse releases their storage. A SECOND parse
 * on ONE engine must rebuild the stacks; reusing the first
 * parse's pointers would write into arena space the rewind
 * handed back. The pin drives two GENERAL parses over one
 * preprocessor with the mid stream handoff: the first "x+y"
 * stops at the ';' (the caller's terminator), the caller takes
 * the leftover ';' back, pulls the next two tokens, and seeds
 * them for the second parse (the sc_expr_seed contract, exactly
 * the declaration parser's protocol). Between the parses a
 * pattern block claims the rewound arena region where the first
 * parse's stacks lived: a dangling write from the second parse
 * clobbers the pattern, and the second parse's spool records
 * corrupt. Both parses must return SC_OK with sane records.
 */
static void general_two_parses_stack_lifetime(void)
{
    ExRun r;
    unsigned char *pattern;
    size_t i;
    SC_Token leftover;
    SC_Token seed_first;
    SC_Token seed_second;
    uint16_t cursor = 0u;
    SC_ResourceId first_member;
    uint32_t class_id;

    SC_TEST_ASSERT(ex_begin_general_xy(&r, "x+y;x*y\n"));
    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_expressions, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_emitted, 3u);

    /* The handoff: take the terminator back, pull the next two
     * tokens (x and '*'; the preprocessor then stands before
     * 'y'), and seed the engine for the second parse. */
    SC_TEST_ASSERT(sc_expr_take_leftover(r.engine, &leftover));
    SC_TEST_ASSERT_EQ_U64((uint64_t)leftover.kind,
                          (uint64_t)SC_TOKEN_SEMICOLON);
    SC_TEST_ASSERT(sc_pp_next(r.pp, &seed_first) == SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)seed_first.kind,
                          (uint64_t)SC_TOKEN_IDENTIFIER);
    SC_TEST_ASSERT(sc_pp_next(r.pp, &seed_second) == SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)seed_second.kind,
                          (uint64_t)SC_TOKEN_STAR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_expr_seed(r.engine, &seed_first,
                               &seed_second),
        (uint64_t)SC_OK);

    /* Claim the rewound region where the first parse's stacks
     * lived, with a sentinel pattern. */
    pattern = (unsigned char *)sc_arena_alloc(
        &r.scratch, 512u, _Alignof(unsigned char));
    SC_TEST_ASSERT(pattern != NULL);
    for (i = 0u; i < 512u; ++i) {
        pattern[i] = 0xa5u;
    }

    ex_do_parse_assignment(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.parse_status,
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_diag_errors, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.stat_expressions, 2u);

    /* The sentinel survived: the second parse rebuilt its
     * stacks instead of writing through the first parse's
     * dangling pointers. */
    for (i = 0u; i < 512u; ++i) {
        SC_TEST_ASSERT_EQ_U64(pattern[i], 0xa5u);
    }

    /* Both parses' records are sane: BEGIN, the x+y chain (two
     * loads, the ADD), the x*y chain (two loads, the IMUL),
     * END. The second parse's loads reuse the same first class
     * member as the first (the registers were released). */
    ex_collect_records(&r);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.record_count, 8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.finalize_status,
                          (uint64_t)SC_OK);
    class_id = sc_target_class_for_width(r.target, 4u);
    first_member = sc_target_class_next_member(r.target, class_id,
                                               &cursor);
    SC_TEST_ASSERT(first_member != SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 1u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 2u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 3u),
                          (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 4u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 0u)->reg,
        (uint64_t)first_member);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)ex_rec_operand(&r, 4u, 1u)->value.memory.symbol_id,
        1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 5u),
                          (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)ex_rec_opcode(&r, 6u),
                          (uint64_t)SC_OP_IMUL);
    /* The second parse's result is the IMUL register of type
     * int. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)r.value.type_id,
                          (uint64_t)SC_TYPE_ID_INT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)r.value.u.scalar,
        (uint64_t)ex_rec_operand(&r, 6u, 0u)->reg);
    ex_run_end(&r);
}

/*
 * Conversion to bool NORMALIZES (C23 6.3.1.2): any nonzero value
 * becomes 1, and 0 stays 0 — not a mask to the record's 1 byte
 * width. Probed: gcc accepts _Static_assert((_Bool)2 == 1, "")
 * and _Static_assert((_Bool)0 == 0, "").
 */
static void const_cast_bool_normalizes(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "(bool)2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_BOOL;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_BOOL, 1u);
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "(bool)0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_BOOL;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_BOOL, 0u);
    ex_run_end(&r);
}

/*
 * The l and ll suffixes split on the radix (C23 6.4.3.2): a
 * DECIMAL literal beyond the signed range has no type (the too
 * large diagnostic), while an octal, hex, or binary literal
 * falls back to the UNSIGNED candidate — 0x8000000000000000L is
 * unsigned long and 0x8000000000000000LL is unsigned long long.
 * Probed: gcc accepts int a[0x8000000000000000L] with the
 * literal of type unsigned long (its complaint, if any, is the
 * array size, never the literal) and rejects the decimal
 * 9223372036854775808L (integer constant too large for its
 * type under -pedantic-errors).
 */
static void const_long_suffix_radix_fallback(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "0x8000000000000000L\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG,
                       UINT64_C(0x8000000000000000));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "0x8000000000000000LL\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULLONG,
                       UINT64_C(0x8000000000000000));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "9223372036854775808L\n",
                                false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("too large"));
    ex_run_end(&r);
}

/*
 * The controlling expression of ?: and the operand of ! must
 * have scalar type (C23 6.5.15, 6.5.3.3); the M5 scalar surface
 * is the integer kinds. A cast to void produces the void typed
 * placeholder, and both forms reject it. Probed: gcc rejects
 * (void)0?1:2 ("void value not ignored as it ought to be") and
 * !(void)0 ("invalid use of void expression").
 */
static void const_controlling_scalar_type(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "(void)0?1:2\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_VOID;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("scalar type"));
    ex_run_end(&r);

    SC_TEST_ASSERT(ex_run_begin(&r, "!(void)0\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_typename_ctx.forced_id = SC_TYPE_ID_VOID;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains("scalar type"));
    ex_run_end(&r);
}

/*
 * alignof of an incomplete type is diagnosed, matching sizeof:
 * the tag row interned through sc_type_tag stays incomplete
 * until M8. Probed: gcc rejects _Alignof(struct s) with an
 * incomplete tag ("invalid application of '_Alignof' to
 * incomplete type 'struct s'").
 */
static void const_alignof_incomplete(void)
{
    ExRun r;
    uint32_t tag = 0u;

    SC_TEST_ASSERT(ex_run_begin(&r, "alignof(int)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    SC_TEST_ASSERT(sc_type_tag(r.types, SC_TYPE_STRUCT, &tag)
                   == SC_OK);
    SC_TEST_ASSERT(tag != 0u);
    ex_typename_ctx.forced_id = tag;
    (void)sc_expr_set_typename_parser(r.engine,
                                      ex_typename_callback,
                                      &ex_typename_ctx);
    ex_do_parse_constant(&r);
    ex_assert_const_error(&r);
    SC_TEST_ASSERT(ex_message_contains(
        "alignof of an incomplete type"));
    ex_run_end(&r);
}

/*
 * Nested suppression windows (the W5-F1 major): every window
 * saves the enclosing mode in the operator entry that opened it
 * and the closing reduce restores it, so windows nest in any
 * order. The distinguishing constant case: inside the dead
 * right operand of a decided &&, a nested conditional's TAKEN
 * arm stays dead — its fold undefined behavior is swallowed
 * (a mode reset to 0 at the conditional's ':' would leak the
 * division diagnostic). Probed: gcc accepts
 * int x[(0&&(0?1/0:1/0))==0] with no division diagnostic.
 */
static void const_dead_arm_window_nesting(void)
{
    ExRun r;

    SC_TEST_ASSERT(ex_run_begin(&r, "0&&(0?1/0:1/0)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, false, SC_TYPE_ID_INT, 0u);
    ex_run_end(&r);

    /* The plain dead arm forms still fold with the fold
     * diagnostic swallowed. */
    SC_TEST_ASSERT(ex_run_begin(&r, "sizeof(0?1/0:2)\n", false));
    SC_TEST_ASSERT(ex_engine_const(&r) != NULL);
    ex_do_parse_constant(&r);
    ex_assert_const_ok(&r, true, SC_TYPE_ID_ULONG, 4u);
    ex_run_end(&r);
}

/* ---------------------------------------------------------------- */
/* Table                                                             */
/* ---------------------------------------------------------------- */

const SC_Test sc_expression_test_table[] = {
    /* Group 1: constant expressions */
    {"expression/const_literal_radix_forms",
     const_literal_radix_forms},
    {"expression/const_literal_suffix_typing",
     const_literal_suffix_typing},
    {"expression/const_z_suffix_lexer_gap",
     const_z_suffix_lexer_gap},
    {"expression/const_ullong_sign_gap",
     const_ullong_sign_gap},
    {"expression/const_first_fit_boundaries",
     const_first_fit_boundaries},
    {"expression/const_char_constants", const_char_constants},
    {"expression/const_bool_keywords", const_bool_keywords},
    {"expression/const_precedence_flat", const_precedence_flat},
    {"expression/const_unary_operators", const_unary_operators},
    {"expression/const_unsigned_wrap", const_unsigned_wrap},
    {"expression/const_comparisons_unsigned",
     const_comparisons_unsigned},
    {"expression/const_sizeof_type_form", const_sizeof_type_form},
    {"expression/const_alignof_type_form",
     const_alignof_type_form},
    {"expression/const_sizeof_unparenthesized",
     const_sizeof_unparenthesized},
    {"expression/const_sizeof_trailing_protocol",
     const_sizeof_trailing_protocol},
    {"expression/const_groups_single_primary",
     const_groups_single_primary},
    {"expression/const_negative_undeclared",
     const_negative_undeclared},
    {"expression/const_negative_comma_call_assign",
     const_negative_comma_call_assign},
    {"expression/const_negative_incdec",
     const_negative_incdec},
    {"expression/const_negative_fold_ub",
     const_negative_fold_ub},
    {"expression/const_negative_literals_unsupported",
     const_negative_literals_unsupported},
    {"expression/const_negative_live_shortcircuit_arm",
     const_negative_live_shortcircuit_arm},
    {"expression/const_gap_dead_branch_suppression",
     const_gap_dead_branch_suppression},
    {"expression/const_gap_conditional_operator",
     const_gap_conditional_operator},
    {"expression/const_gap_group_close", const_gap_group_close},
    {"expression/const_gap_cast_unreachable",
     const_gap_cast_unreachable},
    {"expression/const_entry_assignment_constant_only",
     const_entry_assignment_constant_only},
    {"expression/engine_lifecycle_contract",
     engine_lifecycle_contract},
    /* Group 2: general mode */
    {"expression/general_add_records", general_add_records},
    {"expression/general_flat_binary_records",
     general_flat_binary_records},
    {"expression/general_mul_fold_records",
     general_mul_fold_records},
    {"expression/general_chain_allocation",
     general_chain_allocation},
    {"expression/general_div_recipe", general_div_recipe},
    {"expression/general_mod_recipe", general_mod_recipe},
    {"expression/general_variable_shift_recipe",
     general_variable_shift_recipe},
    {"expression/general_immediate_shift_recipe",
     general_immediate_shift_recipe},
    {"expression/general_compare_recipes",
     general_compare_recipes},
    {"expression/general_narrow_load_records",
     general_narrow_load_records},
    {"expression/general_store_records", general_store_records},
    {"expression/general_compound_and_incdec_records",
     general_compound_and_incdec_records},
    {"expression/general_group_and_comma",
     general_group_and_comma},
    {"expression/general_sizeof_records", general_sizeof_records},
    {"expression/general_typename_absent_diagnosed",
     general_typename_absent_diagnosed},
    {"expression/general_undeclared_recovery",
     general_undeclared_recovery},
    {"expression/general_const_qualified_store",
     general_const_qualified_store},
    {"expression/general_counters", general_counters},
    {"expression/general_gap_shortcircuit",
     general_gap_shortcircuit},
    {"expression/general_gap_conditional",
     general_gap_conditional},
    {"expression/general_gap_cast", general_gap_cast},
    {"expression/general_suppress_nesting_windows",
     general_suppress_nesting_windows},
    {"expression/general_two_parses_stack_lifetime",
     general_two_parses_stack_lifetime},
    /* Group 3: W5-F1 review pins (constant mode) */
    {"expression/const_cast_bool_normalizes",
     const_cast_bool_normalizes},
    {"expression/const_long_suffix_radix_fallback",
     const_long_suffix_radix_fallback},
    {"expression/const_controlling_scalar_type",
     const_controlling_scalar_type},
    {"expression/const_alignof_incomplete",
     const_alignof_incomplete},
    {"expression/const_dead_arm_window_nesting",
     const_dead_arm_window_nesting},
};

const size_t sc_expression_test_table_count =
    sizeof(sc_expression_test_table) / sizeof(sc_expression_test_table[0]);
