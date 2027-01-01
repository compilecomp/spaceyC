/*
 * Assembly writer tests (design sections 3.7, 4.9, 5.3; the test
 * battery of the W5-B brief).
 *
 * The writer is exercised end to end: a spool is built through the
 * public spool interface over the active target description, a
 * symbol is interned and bound in a live symbol table (SYMBOL
 * operands carry the symbol table index; the writer resolves the
 * interned spelling), the finalized spool is written to a
 * descriptor under "build", and the text is read back through the
 * scstd file layer and compared line by line with the expected
 * rendering.
 *
 * Expected lines are derived through the same description accessors
 * the writer uses (mnemonics, register spellings at the operand
 * width, condition names, directive and comment spellings, the
 * interned symbol name): no architecture register name is
 * hardcoded. Three kinds of literal are pinned deliberately as the
 * writer's own documented syntax profile data: the size prefix
 * words ("byte", "word", "dword", "qword"), the "ptr"/"rip"
 * keywords and operand punctuation, and the M5 label scheme
 * ".Lsc_<identity>_<label>" / ".Lsc_fn_<identity>" (design 3.7 with
 * the identity standing for the function name; documented in
 * src/assembly.c). Immediates and displacements are the test's own
 * record data. The x86-64 description's comment prefix is currently
 * a double quote; every expected comment line builds it through
 * sc_target_asm_comment_prefix.
 *
 * The tests link with the real target description module
 * (sc_target_activate) and the interner and symbol modules; they
 * are wired into the aggregate test binary by the orchestrator.
 * The test binary runs from the repository root (the make harness
 * does): temporary output lives under "build", created by the
 * fixture when missing via POSIX mkdir(2) (the scstd file layer
 * has no mkdir service; test infrastructure, allowed).
 *
 * No GCC probes were needed: no C23 semantic corner arises in this
 * battery.
 */

#define _POSIX_C_SOURCE 200809L /* mkdir(2), getpid(2) */

#include "assembly.h"
#include "interner.h"
#include "symbol.h"
#include "target_x86_64.h"
#include "scstd/arena.h"
#include "scstd/file.h"
#include "test_harness.h"
#include "tests/test_print.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- fixture ----------------------------------------------------------- */

typedef struct {
    SC_Arena arena;            /* scratch borrowed by spool and writer */
    const SC_TargetDesc *target;
    SC_Interner *interner;     /* the process singleton, created here  */
    uint32_t name_id;          /* interned spelling of the test symbol */
    SC_SymbolTable *symbols;   /* the singleton table, created here    */
    uint32_t symbol_index;     /* operands carry this index plus one   */
    SC_Spool *spool;
    SC_AsmWriter *writer;
    char out_path[64];         /* "build/scasmtest.<pid>"              */
    SC_String out_path_str;
    SC_File out_file;          /* the writer's descriptor              */
    bool out_open;
} at_Fixture;

static bool at_ensure_build_dir(void)
{
    return mkdir("build", 0775) == 0 || errno == EEXIST;
}

static SC_String at_str(const char *text)
{
    SC_String out;
    size_t length = 0u;

    while (text[length] != '\0') {
        ++length;
    }
    out.data = text;
    out.length = length;
    return out;
}

static const SC_TargetDesc *at_target(void)
{
    if (sc_target_active() == NULL && sc_target_activate() != SC_OK) {
        return NULL;
    }
    return sc_target_active();
}

/* Builds the per process output path "build/scasmtest.<pid>". The
 * test binary is one process running suites serially, so the pid
 * makes the name unique; O_TRUNC absorbs crash leftovers. */
static void at_output_path(at_Fixture *fx)
{
    static const char stem[] = "build/scasmtest.";
    size_t used = 0u;
    uint64_t pid = (uint64_t)getpid();
    char digits[20];
    size_t count = 0u;

    while (stem[used] != '\0') {
        fx->out_path[used] = stem[used];
        ++used;
    }
    do {
        digits[count] = (char)('0' + (int)(pid % 10u));
        ++count;
        pid /= 10u;
    } while (pid != 0u && count < sizeof(digits));
    while (count != 0u && used + 1u < sizeof(fx->out_path)) {
        --count;
        fx->out_path[used] = digits[count];
        ++used;
    }
    fx->out_path[used] = '\0';
    fx->out_path_str.data = fx->out_path;
    fx->out_path_str.length = used;
}

/*
 * Creates the full fixture for one function: active description,
 * interner with the test symbol interned, live symbol table with
 * the symbol bound, and a target bound spool with the given
 * identity. False on any setup failure.
 */
static bool at_setup(at_Fixture *fx, uint64_t identity)
{
    SC_String name;
    SC_SymbolInsertStatus insert_status;
    SC_Status status;

    fx->interner = NULL;
    fx->symbols = NULL;
    fx->spool = NULL;
    fx->writer = NULL;
    fx->out_open = false;

    if (!at_ensure_build_dir()) {
        return false;
    }
    if (sc_arena_init(&fx->arena, 0u, 0u) != SC_OK) {
        return false;
    }
    fx->target = at_target();
    if (fx->target == NULL) {
        sc_arena_destroy(&fx->arena);
        return false;
    }

    fx->interner = sc_interner_create();
    if (fx->interner == NULL) {
        sc_arena_destroy(&fx->arena);
        return false;
    }
    name = at_str("g_counter");
    if (sc_interner_intern(fx->interner, name, &fx->name_id) != SC_OK) {
        sc_interner_destroy(fx->interner);
        sc_arena_destroy(&fx->arena);
        return false;
    }

    fx->symbols = sc_symbol_table_create();
    if (fx->symbols == NULL) {
        /* A previous test may have failed before its teardown; the
         * singleton destroy releases the live table whatever the
         * handle (src/symbol.c documents the pattern). */
        sc_symbol_table_destroy(NULL);
        fx->symbols = sc_symbol_table_create();
    }
    if (fx->symbols == NULL) {
        sc_interner_destroy(fx->interner);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    /*
     * The dummy binding keeps this fixture close to the original
     * wave 5 review fixture. The harmonized encoding (recorded in
     * src/expression.c and src/assembly.c): SYMBOL operands and
     * memory relocations carry the symbol table index plus one,
     * because 0 is reserved for the absolute form in the
     * relocation union; the writer decodes with the same offset.
     */
    {
        uint32_t dummy_name = 0u;
        SC_SymbolInsertStatus dummy_status;
        uint32_t dummy_index = 0u;

        if (sc_interner_intern(fx->interner, at_str("g_dummy"),
                               &dummy_name) != SC_OK ||
            sc_symbol_insert(fx->symbols, SC_NS_ORDINARY, dummy_name,
                             SC_SYMBOL_OBJECT, 0u, 0u, &dummy_status,
                             &dummy_index) != SC_OK) {
            sc_symbol_table_destroy(fx->symbols);
            sc_interner_destroy(fx->interner);
            sc_arena_destroy(&fx->arena);
            return false;
        }
    }
    status = sc_symbol_insert(fx->symbols, SC_NS_ORDINARY, fx->name_id,
                              SC_SYMBOL_OBJECT, 0u, 0u, &insert_status,
                              &fx->symbol_index);
    if (status != SC_OK || insert_status != SC_SYMBOL_INSERTED ||
        fx->symbol_index == 0u) {
        sc_symbol_table_destroy(fx->symbols);
        sc_interner_destroy(fx->interner);
        sc_arena_destroy(&fx->arena);
        return false;
    }

    status = sc_spool_create(&fx->spool, at_str("build"), at_str("at_test"),
                             identity, sc_target_fingerprint(fx->target),
                             &fx->arena);
    if (status != SC_OK) {
        sc_symbol_table_destroy(fx->symbols);
        sc_interner_destroy(fx->interner);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_spool_set_target(fx->spool, fx->target) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_symbol_table_destroy(fx->symbols);
        sc_interner_destroy(fx->interner);
        sc_arena_destroy(&fx->arena);
        return false;
    }

    at_output_path(fx);
    return true;
}

static void at_teardown(at_Fixture *fx)
{
    sc_asm_destroy(fx->writer);
    sc_spool_destroy(fx->spool);
    if (fx->out_open) {
        sc_file_close(&fx->out_file);
    }
    (void)sc_file_unlink(fx->out_path_str);
    sc_symbol_table_destroy(fx->symbols);
    sc_interner_destroy(fx->interner);
    sc_arena_destroy(&fx->arena);
}

/* Opens the output path read/write, truncated. */
static bool at_open_output(at_Fixture *fx)
{
    SC_Status status;

    status = sc_file_open(&fx->out_file, fx->out_path_str, true, true,
                          true, true);
    if (status != SC_OK) {
        return false;
    }
    fx->out_open = true;
    return true;
}

/* Reads the whole output back from offset zero. */
static bool at_read_output(at_Fixture *fx, char *buffer, size_t capacity,
                           size_t *got)
{
    if (sc_file_seek(&fx->out_file, 0u) != SC_OK) {
        return false;
    }
    return sc_file_read(&fx->out_file, buffer, capacity, got) == SC_OK;
}

/* ---- record builders --------------------------------------------------- */

static SC_Instruction at_rec(uint16_t opcode)
{
    SC_Instruction record = {0};

    record.opcode = opcode;
    return record;
}

static SC_Operand at_reg(uint8_t id, uint8_t width)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_REGISTER;
    operand.width = width;
    operand.reg = id;
    return operand;
}

static SC_Operand at_imm(uint64_t value, uint8_t width)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_IMMEDIATE;
    operand.width = width;
    operand.value.immediate = value;
    return operand;
}

static SC_Operand at_label_ref(uint32_t label_id)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_LABEL;
    operand.value.label_id = label_id;
    return operand;
}

static SC_Operand at_mem(uint8_t width)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_MEMORY;
    operand.width = width;
    return operand;
}

/* ---- expected line construction ---------------------------------------- */

typedef struct {
    char data[256];
    size_t len;
} at_Line;

static void at_line_reset(at_Line *line)
{
    line->len = 0u;
    line->data[0] = '\0';
}

static bool at_line_add_bytes(at_Line *line, const char *data, size_t len)
{
    size_t i;

    if (line->len + len > sizeof(line->data) - 1u) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        line->data[line->len + i] = data[i];
    }
    line->len += len;
    line->data[line->len] = '\0';
    return true;
}

static bool at_line_add_cstr(at_Line *line, const char *text)
{
    size_t len = 0u;

    while (text[len] != '\0') {
        ++len;
    }
    return at_line_add_bytes(line, text, len);
}

static bool at_line_add_str(at_Line *line, SC_String text)
{
    if (text.length != 0u && text.data == NULL) {
        return false;
    }
    return at_line_add_bytes(line, text.data, text.length);
}

static bool at_line_add_u64(at_Line *line, uint64_t value)
{
    char digits[20];
    size_t count = 0u;
    size_t i;

    do {
        digits[count] = (char)('0' + (int)(value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));
    for (i = 0u; i < count; ++i) {
        if (!at_line_add_bytes(line, &digits[count - 1u - i], 1u)) {
            return false;
        }
    }
    return true;
}

static bool at_line_add_i64(at_Line *line, int64_t value)
{
    uint64_t magnitude;

    if (value >= 0) {
        return at_line_add_u64(line, (uint64_t)value);
    }
    magnitude = (uint64_t)(-(value + 1)) + 1u;
    return at_line_add_cstr(line, "-") &&
           at_line_add_u64(line, magnitude);
}

static bool at_line_equal(const at_Line *line, const char *data,
                          size_t len)
{
    size_t i;

    if (line->len != len) {
        return false;
    }
    for (i = 0u; i < len; ++i) {
        if (line->data[i] != data[i]) {
            return false;
        }
    }
    return true;
}

/* "<comment prefix> <text> <number>": the writer's comment shape. */
static bool at_line_comment(at_Line *line, const SC_TargetDesc *target,
                            const char *text, uint64_t number)
{
    at_line_reset(line);
    return at_line_add_str(line,
                           sc_target_asm_comment_prefix(target)) &&
           at_line_add_cstr(line, " ") && at_line_add_cstr(line, text) &&
           at_line_add_cstr(line, " ") &&
           at_line_add_u64(line, number);
}

/* ".Lsc_fn_<identity>:" */
static bool at_line_function_label(at_Line *line, uint64_t identity)
{
    at_line_reset(line);
    return at_line_add_cstr(line, ".Lsc_fn_") &&
           at_line_add_u64(line, identity) &&
           at_line_add_cstr(line, ":");
}

/* Appends ".Lsc_<identity>_<label>" with a trailing ':' when
 * definition. A pure appender: callers compose branch lines by
 * prefixing the mnemonic. */
static bool at_line_local_label(at_Line *line, uint64_t identity,
                                uint32_t label_id, bool definition)
{
    return at_line_add_cstr(line, ".Lsc_") &&
           at_line_add_u64(line, identity) &&
           at_line_add_cstr(line, "_") &&
           at_line_add_u64(line, (uint64_t)label_id) &&
           (definition ? at_line_add_cstr(line, ":") : true);
}

/* The writer's size prefix word for a width (its own syntax
 * profile table; see the file header). */
static const char *at_size_word(uint8_t width)
{
    switch (width) {
    case 1u:
        return "byte";
    case 2u:
        return "word";
    case 4u:
        return "dword";
    default:
        return "qword";
    }
}

/*
 * CODE VS BRIEF DISCREPANCY, pinned deliberately (reported to the
 * orchestrator): src/assembly.c joins the operand slots with ", "
 * but writes NO separator between the mnemonic and the first
 * operand (sc_asm_render_record, src/assembly.c:790-801), so the
 * rendered line is "movrax, rcx" where the wave 5 brief specifies
 * "mnemonic dst, src" ("mov rax, rcx") and GNU assembler syntax
 * requires the space. Per the task instructions these tests pin
 * the implementation's actual behavior: this helper mirrors the
 * writer's separator rule exactly, and a fix in src/assembly.c
 * flips exactly these comparisons (the mismatch diagnostics name
 * every affected line).
 */
static bool at_line_add_operand_sep(at_Line *line, uint8_t slot)
{
    /* The wave 5 review input fixed the missing separator: the
     * mnemonic is followed by one blank, further operands by a
     * comma (GNU as Intel syntax; src/assembly.c). */
    return at_line_add_cstr(line, slot == 0u ? " " : ", ");
}

/* The register spelling of a memory ADDRESS register: rendered at
 * the view's own width (sc_target_resource_width), the writer's
 * documented rule. */
static bool at_line_add_address_register(at_Line *line,
                                         const SC_TargetDesc *target,
                                         uint8_t id)
{
    uint16_t bits = sc_target_resource_width(target, (SC_ResourceId)id);
    uint8_t width;

    if (bits == 0u || (bits & 7u) != 0u || bits > 64u) {
        return false;
    }
    width = (uint8_t)(bits / 8u);
    return at_line_add_str(
        line, sc_target_resource_spelling(target, (SC_ResourceId)id,
                                          width));
}

/* ---- output text reader ------------------------------------------------- */

typedef struct {
    const char *data;
    size_t len;
    size_t pos;
} at_Text;

/*
 * Extracts the next '\n' terminated line (without the newline).
 * False at the end of the text, or when the remainder is not
 * newline terminated (the writer ends every line with '\n').
 */
static bool at_text_next(at_Text *text, at_Line *out)
{
    size_t start;
    size_t scan;

    if (text->pos >= text->len) {
        return false;
    }
    start = text->pos;
    scan = start;
    while (scan < text->len && text->data[scan] != '\n') {
        ++scan;
    }
    if (scan >= text->len) {
        return false; /* no terminating newline */
    }
    at_line_reset(out);
    if (!at_line_add_bytes(out, text->data + start, scan - start)) {
        return false;
    }
    text->pos = scan + 1u;
    return true;
}

/* Compares the next output line with the expected line. On
 * mismatch the actual line is printed through the harness print
 * helpers so failures name the diverging text. */
static bool at_expect_line(at_Text *text, const at_Line *expected)
{
    at_Line actual;

    if (!at_text_next(text, &actual)) {
        return false;
    }
    if (!at_line_equal(&actual, expected->data, expected->len)) {
        sc_test_print_str("assembly: expected <");
        sc_test_print_str(expected->data);
        sc_test_print_str("> got <");
        sc_test_print_str(actual.data);
        sc_test_print_str(">\n");
        return false;
    }
    return true;
}

/* ---- tests ------------------------------------------------------------- */

/*
 * 1. The brief's full function battery: BEGIN, MOV reg,reg,
 *    MOV reg,imm, a RIP relative load through a symbol operand,
 *    CMP, SETcc with a condition, JCC to a defined label, a
 *    skipped TOMBSTONE, LABEL, JMP, an unknown opcode record, and
 *    END. Every line is asserted exactly; the statistics count
 *    rendered records, skipped tombstones, and bytes equal to the
 *    file size.
 */
static void write_full_function_exact_lines(void)
{
    at_Fixture fx;
    SC_Instruction record;
    SC_Operand operand;
    at_Line expected;
    at_Text text;
    char buffer[4096];
    size_t got = 0u;
    uint64_t expected_bytes = 0u;
    uint32_t label_one;
    uint32_t label_two;
    SC_String symbol_name;
    SC_String mnemonic;

    SC_TEST_ASSERT(at_setup(&fx, 7u));

    label_one = sc_spool_new_label(fx.spool);
    label_two = sc_spool_new_label(fx.spool);
    SC_TEST_ASSERT_EQ_U64(label_one, 1u);
    SC_TEST_ASSERT_EQ_U64(label_two, 2u);
    symbol_name = sc_interner_spelling(fx.interner, fx.name_id);
    mnemonic = sc_target_opcode_mnemonic(fx.target,
                                         (SC_TargetOpcode)SC_OP_MOV);

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, rcx */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = at_reg((uint8_t)SC_RES_RCX, 8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov eax, 42 */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    record.operands[0] = at_reg((uint8_t)SC_RES_EAX, 4u);
    record.operands[1] = at_imm(42u, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, qword ptr [rip+g_counter] */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(8u);
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.symbol_id = fx.symbol_index + 1u;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* cmp eax, ecx */
    record = at_rec(SC_OP_CMP);
    record.operand_count = 2u;
    record.operands[0] = at_reg((uint8_t)SC_RES_EAX, 4u);
    record.operands[1] = at_reg((uint8_t)SC_RES_ECX, 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* sete al (condition in aux) */
    record = at_rec(SC_OP_SETCC);
    record.operand_count = 1u;
    record.aux = (uint32_t)SC_COND_X86_64_E;
    record.operands[0] = at_reg((uint8_t)SC_RES_AL, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* .Lsc_7_1: */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_one),
        (uint64_t)SC_OK);

    /* jne .Lsc_7_2 */
    record = at_rec(SC_OP_JCC);
    record.operand_count = 1u;
    record.aux = (uint32_t)SC_COND_X86_64_NE;
    record.label_id = label_two;
    record.operands[0] = at_label_ref(label_two);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* A dead record between the labels: the writer skips it. */
    record = at_rec(SC_OP_TOMBSTONE);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* .Lsc_7_2: */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_two),
        (uint64_t)SC_OK);

    /* jmp .Lsc_7_1 */
    record = at_rec(SC_OP_JMP);
    record.operand_count = 1u;
    record.label_id = label_one;
    record.operands[0] = at_label_ref(label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* An opcode the description does not name: conservative
     * comment rendering (never a fabricated instruction). */
    record = at_rec(400u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_spool_count(fx.spool), 13u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_open_output(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fx.out_file.fd),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_read_output(&fx, buffer, sizeof(buffer), &got));

    text.data = buffer;
    text.len = got;
    text.pos = 0u;

    /* Header block from the description. */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_intel_syntax_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_text_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "function",
                                   7u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* Function label from the identity stamp. */
    SC_TEST_ASSERT(at_line_function_label(&expected, 7u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, rcx (see the separator note above) */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RCX,
                                    8u)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov eax, 42 */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_EAX,
                                    4u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "42"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, qword ptr [rip+g_counter] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr [rip+"));
    SC_TEST_ASSERT(at_line_add_str(&expected, symbol_name));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* cmp eax, ecx */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_opcode_mnemonic(fx.target,
                                  (SC_TargetOpcode)SC_OP_CMP)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_EAX,
                                    4u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_ECX,
                                    4u)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* sete al: the mnemonic embeds the aux condition. */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_opcode_mnemonic(fx.target,
                                  (SC_TargetOpcode)SC_OP_SETCC)));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_condition_name(fx.target,
                                 (uint8_t)SC_COND_X86_64_E)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_AL,
                                    1u)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* .Lsc_7_1: */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_local_label(&expected, 7u, label_one, true));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* jne .Lsc_7_2 */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_opcode_mnemonic(fx.target,
                                  (SC_TargetOpcode)SC_OP_JCC)));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_condition_name(fx.target,
                                 (uint8_t)SC_COND_X86_64_NE)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_local_label(&expected, 7u, label_two,
                                       false));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* .Lsc_7_2: (the tombstone between them produced no line) */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_local_label(&expected, 7u, label_two, true));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* jmp .Lsc_7_1 */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_opcode_mnemonic(fx.target,
                                  (SC_TargetOpcode)SC_OP_JMP)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_local_label(&expected, 7u, label_one,
                                       false));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* The unknown opcode comment. */
    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "unknown opcode",
                                   400u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* End marker. */
    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "end function",
                                   7u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* Nothing else may follow. */
    SC_TEST_ASSERT(!at_text_next(&text, &expected));

    SC_TEST_ASSERT_EQ_U64((uint64_t)got, expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer),
                          expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 12u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_skipped(fx.writer), 1u);

    at_teardown(&fx);
}

/*
 * 2. Memory operand forms: a spill slot operand rendered through
 *    the frame base, base plus index times scale plus displacement,
 *    the absolute [disp] form, RIP relative forms with and without
 *    a symbol and with positive and negative addends.
 */
static void memory_operand_forms(void)
{
    at_Fixture fx;
    SC_Instruction record;
    SC_Operand operand;
    SC_Operand slot_operand;
    at_Line expected;
    at_Text text;
    char buffer[4096];
    size_t got = 0u;
    uint64_t expected_bytes = 0u;
    uint32_t slot;
    SC_String mnemonic;
    SC_String symbol_name;

    SC_TEST_ASSERT(at_setup(&fx, 2u));

    mnemonic = sc_target_opcode_mnemonic(fx.target,
                                         (SC_TargetOpcode)SC_OP_MOV);
    symbol_name = sc_interner_spelling(fx.interner, fx.name_id);

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov qword ptr [rbp-8], rdx: the spill slot operand of the
     * spool's own slot space, so the frame base and displacement
     * come from the tested modules themselves. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_spill_slot_alloc(fx.spool, 8u, &slot),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_spill_slot_operand(fx.spool, slot, 8u,
                                              &slot_operand),
        (uint64_t)SC_OK);
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    record.operands[0] = slot_operand;
    record.operands[1] = at_reg((uint8_t)SC_RES_RDX, 8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, qword ptr [rbp+rax*8+16] */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(8u);
    operand.base = (uint8_t)SC_RES_RBP;
    operand.index = (uint8_t)SC_RES_RAX;
    operand.scale = 8u;
    operand.value.memory.displacement = 16;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, qword ptr [rip+g_counter+16] */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(8u);
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.symbol_id = fx.symbol_index + 1u;
    operand.value.memory.displacement = 16;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, qword ptr [rip+g_counter-16] */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(8u);
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.symbol_id = fx.symbol_index + 1u;
    operand.value.memory.displacement = -16;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov eax, dword ptr [42]: the absolute form. */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(4u);
    operand.value.memory.displacement = 42;
    record.operands[0] = at_reg((uint8_t)SC_RES_EAX, 4u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* mov rax, qword ptr [rip+8]: RIP relative without a symbol. */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = at_mem(8u);
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.displacement = 8;
    record.operands[0] = at_reg((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_open_output(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fx.out_file.fd),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_read_output(&fx, buffer, sizeof(buffer), &got));

    text.data = buffer;
    text.len = got;
    text.pos = 0u;

    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_intel_syntax_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_text_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "function",
                                   2u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_function_label(&expected, 2u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov qword ptr [rbp-8], rdx, built from the slot operand's
     * own fields (base resource, negative displacement). */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr ["));
    SC_TEST_ASSERT(at_line_add_address_register(&expected, fx.target,
                                                slot_operand.base));
    SC_TEST_ASSERT(at_line_add_i64(
        &expected, slot_operand.value.memory.displacement));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "]"));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RDX,
                                    8u)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, qword ptr [rbp+rax*8+16] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr ["));
    SC_TEST_ASSERT(at_line_add_address_register(&expected, fx.target,
                                                (uint8_t)SC_RES_RBP));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "+"));
    SC_TEST_ASSERT(at_line_add_address_register(&expected, fx.target,
                                                (uint8_t)SC_RES_RAX));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "*8+16]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, qword ptr [rip+g_counter+16] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr [rip+"));
    SC_TEST_ASSERT(at_line_add_str(&expected, symbol_name));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "+16]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, qword ptr [rip+g_counter-16] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr [rip+"));
    SC_TEST_ASSERT(at_line_add_str(&expected, symbol_name));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, "-16]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov eax, dword ptr [42] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_EAX,
                                    4u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(4u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr [42]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    /* mov rax, qword ptr [rip+8] */
    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
    SC_TEST_ASSERT(at_line_add_str(
        &expected,
        sc_target_resource_spelling(fx.target, (SC_ResourceId)SC_RES_RAX,
                                    8u)));
    SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, at_size_word(8u)));
    SC_TEST_ASSERT(at_line_add_cstr(&expected, " ptr [rip+8]"));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "end function",
                                   2u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(!at_text_next(&text, &expected));

    SC_TEST_ASSERT_EQ_U64((uint64_t)got, expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer),
                          expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_skipped(fx.writer), 0u);

    at_teardown(&fx);
}

/*
 * 3. Immediate rendering rule (the writer's documented deterministic
 *    choice): project to the operand width, unsigned decimal for
 *    widths 1, 2, and 4, signed decimal for width 8. The spool now
 *    rejects values that are not representable at the width (zero
 *    or sign extended, W5-R3 MOD-6), so the fixture values are in
 *    range, including a sign extended negative that renders
 *    unsigned below width 8.
 */
static void immediate_rendering(void)
{
    at_Fixture fx;
    SC_Instruction record;
    at_Line expected;
    at_Text text;
    char buffer[4096];
    size_t got = 0u;
    size_t i;
    uint64_t expected_bytes = 0u;
    SC_String mnemonic;

    /* (destination register id, register width, immediate value,
     * expected immediate text) */
    static const struct {
        uint16_t reg;
        uint8_t reg_width;
        uint64_t value;
        uint8_t imm_width;
        const char *text;
    } cases[] = {
        { SC_RES_AL, 1u, 0xFFu, 1u, "255" },
        { SC_RES_AL, 1u, UINT64_C(0xFFFFFFFFFFFFFF80), 1u, "128" },
        { SC_RES_AX, 2u, 0xFFFFu, 2u, "65535" },
        { SC_RES_EAX, 4u, 0xFFFFFFFFu, 4u, "4294967295" },
        { SC_RES_RAX, 8u, 42u, 8u, "42" },
        { SC_RES_RAX, 8u, 0xFFFFFFFFFFFFFFFFu, 8u, "-1" }
    };

    SC_TEST_ASSERT(at_setup(&fx, 3u));
    mnemonic = sc_target_opcode_mnemonic(fx.target,
                                         (SC_TargetOpcode)SC_OP_MOV);

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        record = at_rec(SC_OP_MOV);
        record.operand_count = 2u;
        record.operands[0] = at_reg((uint8_t)cases[i].reg,
                                    cases[i].reg_width);
        record.operands[1] = at_imm(cases[i].value,
                                    cases[i].imm_width);
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)sc_spool_append(fx.spool, &record),
            (uint64_t)SC_OK);
    }

    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_open_output(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fx.out_file.fd),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_read_output(&fx, buffer, sizeof(buffer), &got));

    text.data = buffer;
    text.len = got;
    text.pos = 0u;

    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_intel_syntax_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    at_line_reset(&expected);
    SC_TEST_ASSERT(at_line_add_str(
        &expected, sc_target_asm_text_directive(fx.target)));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "function",
                                   3u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(at_line_function_label(&expected, 3u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        at_line_reset(&expected);
        SC_TEST_ASSERT(at_line_add_str(&expected, mnemonic));
        SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 0u));
        SC_TEST_ASSERT(at_line_add_str(
            &expected,
            sc_target_resource_spelling(
                fx.target, (SC_ResourceId)cases[i].reg,
                cases[i].reg_width)));
        SC_TEST_ASSERT(at_line_add_operand_sep(&expected, 1u));
        SC_TEST_ASSERT(at_line_add_cstr(&expected, cases[i].text));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;
    }

    SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "end function",
                                   3u));
    SC_TEST_ASSERT(at_expect_line(&text, &expected));
    expected_bytes += expected.len + 1u;

    SC_TEST_ASSERT(!at_text_next(&text, &expected));

    SC_TEST_ASSERT_EQ_U64((uint64_t)got, expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer),
                          expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_skipped(fx.writer), 0u);

    at_teardown(&fx);
}

/*
 * 3b. Immediate truncation is now a spool rejection (W5-R3
 *     MOD-6): a value whose bits above the width are neither zero
 *     nor the sign extension never reaches the writer, so the
 *     render path has no truncation case to cover.
 */
static void immediate_out_of_range_rejected_at_spool(void)
{
    at_Fixture fx;
    SC_Instruction record;

    SC_TEST_ASSERT(at_setup(&fx, 7u));

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    /* 0x1FF at width 1: the writer formerly printed "255", losing
     * the 0x100 bit; the spool now rejects the append. */
    record = at_rec(SC_OP_MOV);
    record.operand_count = 2u;
    record.operands[0] = at_reg((uint8_t)SC_RES_AL, 1u);
    record.operands[1] = at_imm(UINT64_C(0x1FF), 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_INVALID_ARGUMENT);

    at_teardown(&fx);
}

/*
 * 4. Structural extras: the M6 frame size patch record renders as
 *    a comment carrying aux, and a second sc_asm_write_function
 *    call re-emits the whole function (the header block is
 *    idempotent), doubling the file and the byte counter.
 */
static void frame_patch_and_double_write(void)
{
    at_Fixture fx;
    SC_Instruction record;
    at_Line expected;
    at_Text text;
    char buffer[4096];
    size_t got = 0u;
    uint64_t first_bytes = 0u;
    uint64_t expected_bytes = 0u;
    uint16_t line = 0u;

    SC_TEST_ASSERT(at_setup(&fx, 4u));

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    record = at_rec(SC_OP_FRAME_SIZE_PATCH);
    record.aux = 48u;
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(at_open_output(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fx.out_file.fd),
        (uint64_t)SC_OK);
    first_bytes = sc_asm_stat_bytes(fx.writer);
    SC_TEST_ASSERT(first_bytes > 0u);

    /* A second call appends the same function text again. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fx.out_file.fd),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer),
                          first_bytes * 2u);

    SC_TEST_ASSERT(at_read_output(&fx, buffer, sizeof(buffer), &got));
    SC_TEST_ASSERT_EQ_U64((uint64_t)got, first_bytes * 2u);

    text.data = buffer;
    text.len = got;
    text.pos = 0u;

    /* Both copies, line by line. */
    for (line = 0u; line < 2u; ++line) {
        at_line_reset(&expected);
        SC_TEST_ASSERT(at_line_add_str(
            &expected,
            sc_target_asm_intel_syntax_directive(fx.target)));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;

        at_line_reset(&expected);
        SC_TEST_ASSERT(at_line_add_str(
            &expected, sc_target_asm_text_directive(fx.target)));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;

        SC_TEST_ASSERT(at_line_comment(&expected, fx.target, "function",
                                       4u));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;

        SC_TEST_ASSERT(at_line_function_label(&expected, 4u));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;

        SC_TEST_ASSERT(at_line_comment(&expected, fx.target,
                                       "frame size patch", 48u));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;

        SC_TEST_ASSERT(at_line_comment(&expected, fx.target,
                                       "end function", 4u));
        SC_TEST_ASSERT(at_expect_line(&text, &expected));
        expected_bytes += expected.len + 1u;
    }

    SC_TEST_ASSERT(!at_text_next(&text, &expected));
    SC_TEST_ASSERT_EQ_U64((uint64_t)got, expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 6u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_skipped(fx.writer), 0u);

    at_teardown(&fx);
}

/*
 * 5. Writer creation rejections: NULL arguments, an unfinalized
 *    spool (W5-R3 MINOR-5: the finalized precondition is checked
 *    through sc_spool_finalized, not assumed), an empty spool,
 *    and a spool whose first record is not FUNCTION_BEGIN (the
 *    identity transport lives there). A finalized spool that
 *    starts with FUNCTION_BEGIN is the accepted contrast.
 */
static void create_rejects(void)
{
    at_Fixture fx;
    SC_AsmWriter *writer = NULL;
    SC_Instruction record;

    SC_TEST_ASSERT(at_setup(&fx, 5u));

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(NULL, fx.spool, fx.target, fx.symbols,
                                &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, NULL, fx.target, fx.symbols,
                                &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, NULL, fx.symbols,
                                &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target, NULL,
                                &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target,
                                fx.symbols, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(writer == NULL);

    /* An empty finalized spool carries no FUNCTION_BEGIN. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(writer == NULL);

    at_teardown(&fx);

    /* A spool whose first record is not FUNCTION_BEGIN: the spool
     * accepts a leading TOMBSTONE, the writer must not. */
    SC_TEST_ASSERT(at_setup(&fx, 6u));
    record = at_rec(SC_OP_TOMBSTONE);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(writer == NULL);

    at_teardown(&fx);

    /* An UNFINALIZED spool is rejected even with a perfect record
     * stream: before finalize the on disk header count is not
     * authoritative and label validation has not run (W5-R3
     * MINOR-5). Finalizing the same spool flips the verdict. */
    SC_TEST_ASSERT(at_setup(&fx, 10u));
    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);
    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(!sc_spool_finalized(fx.spool));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(writer == NULL);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_spool_finalized(fx.spool));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(writer != NULL);
    fx.writer = writer;

    at_teardown(&fx);
}

/*
 * 6. Write failures: a negative descriptor is an argument error,
 *    and a read only descriptor fails with SC_IO_ERROR after
 *    handing zero bytes to the kernel (the counter stays truthful).
 *    The descriptor is left open for the caller to close.
 */
static void write_rejects_bad_fds(void)
{
    at_Fixture fx;
    SC_Instruction record;
    SC_File read_only;

    SC_TEST_ASSERT(at_setup(&fx, 8u));

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);
    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, -1),
        (uint64_t)SC_INVALID_ARGUMENT);

    /* A read only descriptor: write(2) fails, zero bytes handed
     * to the kernel; the records counter still counts the two
     * records whose lines were rendered into the buffer before
     * the flush failed (the writer counts rendered records, not
     * flushed ones). */
    SC_TEST_ASSERT(at_open_output(&fx));
    sc_file_close(&fx.out_file);
    fx.out_open = false;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_file_open(&read_only, fx.out_path_str, true,
                               false, false, false),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, read_only.fd),
        (uint64_t)SC_IO_ERROR);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 2u);
    sc_file_close(&read_only);

    /* The NULL tolerant helpers. */
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_skipped(NULL), 0u);
    sc_asm_destroy(NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(NULL, 1),
        (uint64_t)SC_INVALID_ARGUMENT);

    at_teardown(&fx);
}

/*
 * 7. A condition bearing record whose aux is outside the
 *    description's condition table fails the write with
 *    SC_CORRUPT_DATA (nothing was flushed: the failure happens
 *    while the first buffer is still in RAM).
 */
static void condition_out_of_range_rejected(void)
{
    at_Fixture fx;
    SC_Instruction record;
    SC_File fresh;
    uint32_t label_id;

    SC_TEST_ASSERT(at_setup(&fx, 9u));

    label_id = sc_spool_new_label(fx.spool);
    SC_TEST_ASSERT_EQ_U64(label_id, 1u);

    record = at_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_id),
        (uint64_t)SC_OK);

    record = at_rec(SC_OP_JCC);
    record.operand_count = 1u;
    record.aux = (uint32_t)sc_target_condition_count(fx.target);
    record.label_id = label_id;
    record.operands[0] = at_label_ref(label_id);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    record = at_rec(SC_OP_FUNCTION_END);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(fx.spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(fx.spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_create(&fx.writer, fx.spool, fx.target,
                                fx.symbols, &fx.arena),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_file_open(&fresh, fx.out_path_str, true, true,
                               true, true),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_asm_write_function(fx.writer, fresh.fd),
        (uint64_t)SC_CORRUPT_DATA);
    /* Nothing reached the kernel: the failure happens while the
     * first buffer is still in RAM, but the two records rendered
     * before the failing one are counted. */
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_bytes(fx.writer), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_asm_stat_records(fx.writer), 2u);
    {
        uint64_t size = 1u;

        SC_TEST_ASSERT_EQ_U64((uint64_t)sc_file_size(&fresh, &size),
                              (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(size, 0u);
    }
    sc_file_close(&fresh);

    at_teardown(&fx);
}

/* ---- table ------------------------------------------------------------- */

const SC_Test sc_assembly_test_table[] = {
    { "assembly/write_full_function_exact_lines",
      write_full_function_exact_lines },
    { "assembly/memory_operand_forms", memory_operand_forms },
    { "assembly/immediate_rendering", immediate_rendering },
    { "assembly/immediate_out_of_range_rejected_at_spool",
      immediate_out_of_range_rejected_at_spool },
    { "assembly/frame_patch_and_double_write",
      frame_patch_and_double_write },
    { "assembly/create_rejects", create_rejects },
    { "assembly/write_rejects_bad_fds", write_rejects_bad_fds },
    { "assembly/condition_out_of_range_rejected",
      condition_out_of_range_rejected },
};

const size_t sc_assembly_test_table_count =
    sizeof(sc_assembly_test_table) /
    sizeof(sc_assembly_test_table[0]);
