/*
 * Target table generator (design sections 5.5.2, 5.6.2, 9.2; the
 * M5.1 build tooling). Reads the seven .def files under
 * targets/x86_64 and emits, from this one source:
 *
 *   src/target_x86_64.c
 *       the compiled in description tables consumed by src/target.c;
 *   proof/generated/x86_64_target_description.lean
 *       declarative Lean definitions for the proof stack;
 *   targets/x86_64/tables.md
 *       the human readable review table.
 *
 * BUILD TOOLING: this program lives outside the audited compiler
 * core and MAY use stdio and stdlib (common rule 2). It MUST be
 * deterministic: no timestamps, no host state, no random data; the
 * same .def contents always produce byte identical outputs.
 *
 * SELF CONTAINED: this file includes no repository header. The
 * frozen headers live under src/ and include each other as
 * "scstd/base.h", which needs the repository root on the include
 * path, and the two build commands that compile this tool disagree
 * about include flags (make regen-targets passes -Isrc -Iscstd,
 * scripts/verify_generated_targets.sh passes -I.), so no include
 * convention can be assumed. The frozen identity values this
 * generator needs (opcode ids, resource and condition counts, enum
 * orders, flag bits) are therefore carried below as GEN_ constants
 * and name tables, copied from src/target.h and
 * src/target_x86_64.h. Agreement is enforced where it counts: the
 * generated src/target_x86_64.c static asserts every one of these
 * values against the real header enums (vocabulary pins below and
 * in the emitted assert block), so a drifted copy fails the build
 * instead of miscompiling, and src/target.c repeats the design 9.11
 * validation at activation time.
 *
 * Fingerprint: 32 bit FNV-1a over the concatenation of the seven
 * canonicalized .def contents (comments and trailing whitespace
 * stripped, empty lines dropped), in the fixed order registers,
 * instructions, effects, constraints, selector_rules,
 * allocation_costs, abi_sysv. The generator computes the value
 * twice, once per canonicalization pass over independent reads, and
 * refuses to run on when the two differ.
 *
 * Usage: gen_target_tables [def_root] [out_root]. Both default to
 * the working directory (the repository root). def_root must contain
 * the seven .def files under targets/x86_64; out_root receives the
 * three artifacts at their repository relative paths.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * The make regen-targets command carries -Iscstd, and
 * scstd/string.h is the project string layer (it declares sc_strlen
 * and friends, not the C library), so this file MUST NOT include
 * <string.h>: the include would silently resolve to the wrong
 * header. The string and memory operations below are therefore
 * small local helpers with sl_ names over the exact operations the
 * parser needs.
 */
static size_t sl_len(const char *s)
{
    size_t n = 0u;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static int sl_cmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int sl_ncmp(const char *a, const char *b, size_t n)
{
    size_t i;

    for (i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
        if (a[i] == '\0') {
            break;
        }
    }
    return 0;
}

static char *sl_find(char *s, int c)
{
    char *cursor = s;

    while (*cursor != '\0') {
        if ((int)(unsigned char)*cursor == c) {
            return cursor;
        }
        ++cursor;
    }
    return (c == 0) ? cursor : NULL;
}

static int sl_in_set(const char *set, char c)
{
    size_t i;

    for (i = 0u; set[i] != '\0'; ++i) {
        if (set[i] == c) {
            return 1;
        }
    }
    return 0;
}

/* Both strings are bounded by prior length checks at every call. */
static void sl_cpy(char *dst, const char *src)
{
    size_t i = 0u;

    while (src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static void *sl_mcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    size_t i;

    for (i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
    return dst;
}

static void *sl_mset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    size_t i;

    for (i = 0u; i < n; ++i) {
        d[i] = (unsigned char)c;
    }
    return dst;
}

static int sl_mcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *pa = a;
    const unsigned char *pb = b;
    size_t i;

    for (i = 0u; i < n; ++i) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

/*
 * Returns the next line of a NUL terminated buffer, terminating it
 * in place, or NULL at the end. *cursor advances past the line.
 */
static char *next_line(char **cursor)
{
    char *line = *cursor;
    char *nl;

    if (*line == '\0') {
        return NULL;
    }
    nl = sl_find(line, '\n');
    if (nl != NULL) {
        *nl = '\0';
        *cursor = nl + 1;
    } else {
        *cursor = line + sl_len(line);
    }
    return line;
}

/* --- limits (generator side only; the tables are much smaller) --- */

#define MAX_RESOURCES 128
#define MAX_OPCODES 64
#define MAX_CONDITIONS 32
#define MAX_RULES 256
#define MAX_KV 16
#define MAX_LIST 8

/*
 * Frozen identity values, copied from src/target_x86_64.h and
 * src/target.h (see the SELF CONTAINED note above). The generated
 * src/target_x86_64.c pins every value here against the header with
 * a static assert; update both together.
 */

/* Target opcode ids: SC_OP_MOV .. SC_OP_JMP, order is the .def order. */
#define GEN_OP_FIRST 256
#define GEN_OP_COUNT 23
#define GEN_OP_LAST (GEN_OP_FIRST + GEN_OP_COUNT - 1)

/* Resource view rows: SC_RES_RAX .. SC_RES_R15D, ids 1..68. */
#define GEN_RESOURCE_COUNT 68

/* Condition code indices: E NE L LE G GE B BE A AE. */
#define GEN_CONDITION_COUNT 10

/* Register class ids: INT8 INT16 INT32 INT64. */
#define GEN_CLASS_COUNT 4

/* Arithmetic flag bits, src/instruction_effects.h SC_FLAG_*. */
#define GEN_FLAG_CF ((uint32_t)1u << 0)
#define GEN_FLAG_PF ((uint32_t)1u << 1)
#define GEN_FLAG_AF ((uint32_t)1u << 2)
#define GEN_FLAG_ZF ((uint32_t)1u << 3)
#define GEN_FLAG_SF ((uint32_t)1u << 4)
#define GEN_FLAG_OF ((uint32_t)1u << 5)

/* Control flow kinds, src/instruction_effects.h SC_ControlKind. */
#define GEN_CTRL_NONE 0
#define GEN_CTRL_COND_BRANCH 1
#define GEN_CTRL_BRANCH 2
#define GEN_CTRL_RETURN 3

/* ABI role bits, src/target.h SC_TARGET_ABI_*. */
#define GEN_ABI_STACK_POINTER ((uint32_t)1u << 0)
#define GEN_ABI_FRAME_POINTER ((uint32_t)1u << 1)
#define GEN_ABI_RESERVED ((uint32_t)1u << 2)
#define GEN_ABI_CALLER_CLOBBER ((uint32_t)1u << 3)
#define GEN_ABI_CALLEE_PRESERVE ((uint32_t)1u << 4)
#define GEN_ABI_ARGUMENT ((uint32_t)1u << 5)
#define GEN_ABI_RETURN ((uint32_t)1u << 6)

/* Spill slot size ceiling for the ABI sanity validation: a
 * description bug guard, not a profile limit. src/target.c repeats
 * the bound as SC_TARGET_SPILL_SIZE_MAX in its design 9.11
 * activation validator; the value is duplicated because this tool
 * is self contained and includes no repository header, so the two
 * comments cross reference (W5-R3 MINOR-9 aligned the former drift
 * of 8 here against 64 there). */
#define GEN_SPILL_SIZE_MAX ((uint32_t)64u)

/* Rule operand location bits, src/target.h SC_RULE_LOC_*. */
#define GEN_LOC_REGISTER ((uint8_t)1u << 0)
#define GEN_LOC_MEMORY ((uint8_t)1u << 1)
#define GEN_LOC_IMMED ((uint8_t)1u << 2)

/* Rule flag bits, src/target.h SC_RULE_FLAG_* plus the description
 * signedness vocabulary (documented in targets/x86_64/README.md). */
#define GEN_RULE_FLAG_IMM_B ((uint16_t)1u << 0)
#define GEN_RULE_FLAG_IMM64 ((uint16_t)1u << 1)
#define GEN_RULE_FLAG_WRITES_FLAGS ((uint16_t)1u << 2)
#define GEN_RULE_FLAG_COMMUTES ((uint16_t)1u << 3)
#define GEN_RULE_SIGNED ((uint16_t)1u << 4)
#define GEN_RULE_UNSIGNED ((uint16_t)1u << 5)

/* Frozen immediate range enum, src/target.h SC_ImmRange. */
#define GEN_IMM_RANGE_NONE 0
#define GEN_IMM_RANGE_S32 1
#define GEN_IMM_RANGE_U32 2
#define GEN_IMM_RANGE_U64 3

/* Immediate range detail classes. The frozen SC_ImmRange enum of
 * src/target.h has no S8 or S16 member; the detail table keeps the
 * exact encodable class and the frozen projection maps S8 and S16
 * to SC_IMM_RANGE_S32 (documented in constraints.def). */
#define DETAIL_NONE 0u
#define DETAIL_S8 1u
#define DETAIL_S16 2u
#define DETAIL_S32 3u
#define DETAIL_U32 4u
#define DETAIL_U64 5u

#define GEN_RECIPE_MAX_STEPS 4

/*
 * Frozen enum orders as name tables. The index of a name is the
 * enum value (the generated .c pins the orders with static asserts
 * and emits the SC_ spellings, so the header is the authority).
 */
static const char *const GEN_SEMOP_NAMES[] = {
    "MOVE", "LOAD", "STORE", "ADD", "SUB", "MUL", "DIV", "MOD",
    "AND", "OR", "XOR", "NOT", "NEG", "SHL", "SHR", "SAR",
    "CMP_LT", "CMP_GT", "CMP_LE", "CMP_GE", "CMP_EQ", "CMP_NE",
    "BRANCH", "JUMP",
};
#define GEN_SEMOP_COUNT 24

static const char *const GEN_TYPE_NAMES[] = {
    "ANY_INT", "INT1", "INT8", "INT16", "INT32", "INT64",
    "BOOL", "PTR",
};
#define GEN_TYPE_COUNT 8

static const char *const GEN_SOURCE_NAMES[] = {
    "NONE", "A", "B", "RESULT", "RESULT_W1", "RESULT_W2",
    "RESULT_W4", "RESULT_W8", "IMM", "MEM_A", "MEM_R", "FIXED",
    "LABEL",
};
#define GEN_SOURCE_COUNT 13

/* --- fatal error reporting --------------------------------------- */

static void die(const char *fmt, ...)
{
    va_list ap;

    fputs("gen_target_tables: error: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void *xmalloc(size_t size)
{
    void *p = malloc(size);

    if (p == NULL) {
        die("out of memory allocating %zu bytes", size);
    }
    return p;
}

/* --- file reading ------------------------------------------------- */

static char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long len;
    char *buf;

    if (f == NULL) {
        die("cannot open %s", path);
    }
    if (fseek(f, 0L, SEEK_END) != 0) {
        die("cannot seek %s", path);
    }
    len = ftell(f);
    if (len < 0) {
        die("cannot size %s", path);
    }
    rewind(f);
    buf = xmalloc((size_t)len + 1u);
    if (len > 0 && fread(buf, 1u, (size_t)len, f) != (size_t)len) {
        die("short read on %s", path);
    }
    fclose(f);
    buf[len] = '\0';
    *out_len = (size_t)len;
    return buf;
}

/* --- line parsing ------------------------------------------------- */

typedef struct {
    char key[32];
    char value[160];
} KV;

typedef struct {
    char keyword[32];
    KV kv[MAX_KV];
    int nkv;
    int line_number;
} Line;

/*
 * Splits one data line into its record keyword and key=value fields.
 * The line is modified in place. Returns 0 for an empty line (or a
 * pure comment), 1 for a parsed record. Fields are key=value, or the
 * spaced form key = value (also for the plain key records of
 * allocation_costs.def and abi_sysv.def, where the record keyword is
 * the key). Quoted values may contain spaces; the quotes are
 * stripped.
 */
static void parse_line_add_kv(Line *out, const char *key,
                              const char *value)
{
    size_t key_len = sl_len(key);
    size_t value_len = sl_len(value);
    size_t offset = 0u;

    if (out->nkv == MAX_KV) {
        die("line %d: too many fields", out->line_number);
    }
    if (key_len >= sizeof(out->kv[0].key)) {
        die("line %d: key too long", out->line_number);
    }
    if (value_len >= sizeof(out->kv[0].value)) {
        die("line %d: value too long", out->line_number);
    }
    if (value_len >= 2u && value[0] == '"' &&
        value[value_len - 1u] == '"') {
        offset = 1u;
        value_len -= 2u;
    }
    sl_mcpy(out->kv[out->nkv].key, key, key_len + 1u);
    sl_mcpy(out->kv[out->nkv].value, value + offset, value_len);
    out->kv[out->nkv].value[value_len] = '\0';
    ++out->nkv;
}

static int parse_line(char *line, int line_number, Line *out)
{
    char *cursor = line;
    char *pending_key = NULL;
    int field = 0;

    /* A '#' starts a comment, but not inside a quoted value: the
     * assembly comment prefix is itself a '#' (abi_sysv.def). */
    {
        char *scan = line;
        int in_quote = 0;

        while (*scan != '\0') {
            if (*scan == '"') {
                in_quote = !in_quote;
            } else if (*scan == '#' && in_quote == 0) {
                *scan = '\0';
                break;
            }
            ++scan;
        }
    }
    out->nkv = 0;
    out->keyword[0] = '\0';
    out->line_number = line_number;

    for (;;) {
        char *token;
        char *eq;

        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r') {
            ++cursor;
        }
        if (*cursor == '\0') {
            break;
        }
        token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' &&
               *cursor != '\r') {
            if (*cursor == '"') {
                /* key="value with spaces" or a standalone quoted
                 * value: extend the token through the closing
                 * quote. */
                ++cursor;
                while (*cursor != '\0' && *cursor != '"') {
                    ++cursor;
                }
                if (*cursor == '"') {
                    ++cursor;
                }
                break;
            }
            ++cursor;
        }
        if (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' &&
            *cursor != '\r') {
            die("line %d: unterminated quote", line_number);
        }
        if (*cursor != '\0') {
            *cursor = '\0';
            ++cursor;
        }
        if (field == 0) {
            size_t len = sl_len(token);

            if (len >= sizeof(out->keyword)) {
                die("line %d: record keyword too long", line_number);
            }
            sl_mcpy(out->keyword, token, len + 1u);
            field = 1;
            continue;
        }
        if (sl_cmp(token, "=") == 0) {
            /* Spaced key = value form. With no bare key in flight the
             * record keyword itself is the key (the plain key
             * records of allocation_costs.def and abi_sysv.def). */
            if (pending_key == NULL) {
                pending_key = out->keyword;
            }
            continue;
        }
        if (pending_key != NULL) {
            parse_line_add_kv(out, pending_key, token);
            pending_key = NULL;
            continue;
        }
        eq = sl_find(token, '=');
        if (eq == NULL) {
            /* Bare key awaiting a spaced equals sign. */
            pending_key = token;
            continue;
        }
        *eq = '\0';
        parse_line_add_kv(out, token, eq + 1);
    }
    if (pending_key != NULL) {
        die("line %d: key '%s' has no value", line_number, pending_key);
    }
    return field;
}

static const char *kv_get(const Line *line, const char *key)
{
    int i;

    for (i = 0; i < line->nkv; ++i) {
        if (sl_cmp(line->kv[i].key, key) == 0) {
            return line->kv[i].value;
        }
    }
    die("line %d: missing field %s", line->line_number, key);
    return NULL;
}

static long kv_int(const Line *line, const char *key)
{
    const char *v = kv_get(line, key);
    char *end;
    long n = strtol(v, &end, 10);

    if (*end != '\0' || n < 0) {
        die("line %d: field %s is not a number: %s", line->line_number,
            key, v);
    }
    return n;
}

static int kv_yes_no(const Line *line, const char *key)
{
    const char *v = kv_get(line, key);

    if (sl_cmp(v, "yes") == 0) {
        return 1;
    }
    if (sl_cmp(v, "no") == 0) {
        return 0;
    }
    die("line %d: field %s is not yes or no: %s", line->line_number,
        key, v);
    return 0;
}

/* Splits a comma list in place. Returns the item count. */
static int split_list(char *value, char *items[], int max_items)
{
    int count = 0;
    char *cursor = value;

    for (;;) {
        char *comma = sl_find(cursor, ',');

        if (comma != NULL) {
            *comma = '\0';
        }
        if (count == max_items) {
            die("list too long: %s", value);
        }
        items[count++] = cursor;
        if (comma == NULL) {
            break;
        }
        cursor = comma + 1;
    }
    return count;
}

static int split_list_on(char *value, char *items[], int max_items,
                         char separator);

/* --- description model -------------------------------------------- */

typedef struct {
    char name[16];
    uint16_t id;
    uint16_t family;
    uint16_t bit_offset;
    uint16_t bit_width;
    uint32_t abi_flags;
    uint8_t class_count;    /* SC_GenResource.class_count            */
    uint8_t class_ids[4];   /* explicit ids; the count is the
                             * authority (INT8 is id 0, so no
                             * terminator exists)                    */
} GenResource;

typedef struct {
    char name[16];
    uint16_t id;
    char mnemonic[8];
    uint8_t operand_count;
    uint8_t cond_suffix;
} GenOpcode;

typedef struct {
    char name[8];
    uint16_t id;
} GenCondition;

typedef struct {
    uint16_t opcode;
    uint8_t operand_count;
    uint8_t control;
    uint32_t flags_read;
    uint32_t flags_defined;
    uint32_t flags_clobbered;
    uint8_t mem_flags;
    uint8_t mem_width;
    uint8_t may_trap;
    uint8_t observable;
    uint8_t deletable;
    uint8_t barrier;
    uint8_t defines_family;
    uint16_t implicit_read[4];
    int implicit_read_count;
    uint16_t implicit_write[4];
    int implicit_write_count;
} GenEffect;

typedef struct {
    uint8_t reg_mask;   /* bit 0: width 1, bit 1: width 2, bit 2:
                           width 4, bit 3: width 8 */
    uint8_t mem;
    uint8_t imm;
    uint8_t imm_detail; /* DETAIL_* */
} GenSlot;

/* One recipe step, mirroring SC_RecipeStep of src/target.h (the
 * generated .c initializes the header type from these values). */
typedef struct {
    uint16_t opcode;
    uint8_t condition;
    uint8_t operand_count;
    uint8_t sources[3];
    uint8_t widths[3];
    uint16_t operand_resources[3];
} GenStep;

/* One selector rule, mirroring SC_SelectorRule of src/target.h. */
typedef struct {
    uint16_t id;
    uint16_t version;
    uint8_t op;
    uint16_t flags;
    uint8_t result_type;
    uint8_t operand_a_type;
    uint8_t operand_b_type;
    uint8_t operand_a_locs;
    uint8_t operand_b_locs;
    uint8_t result_width;
    uint16_t result_resource;
    uint8_t recipe_len;
    GenStep recipe[GEN_RECIPE_MAX_STEPS];
    uint32_t cost;
} GenRule;

typedef struct {
    GenResource resources[MAX_RESOURCES];
    int resource_count;
    GenOpcode opcodes[MAX_OPCODES];
    int opcode_count;
    GenCondition conditions[MAX_CONDITIONS];
    int condition_count;
    GenEffect effects[MAX_OPCODES];
    GenSlot slots[MAX_OPCODES][3];
    GenRule rules[MAX_RULES];
    int rule_count;
    uint32_t cost_move;
    uint32_t cost_spill;
    uint32_t cost_reload;
    uint32_t cost_call_clobber;
    uint16_t argseq[4][6]; /* index: 0 = width 8, 1 = 4, 2 = 2, 3 = 1 */
    uint16_t retseq[4];
    uint16_t frame_base;
    uint16_t stack_pointer;
    uint16_t spill_size;
    uint16_t spill_align;
    char target_name[48];
    char syntax_intel[48];
    char syntax_text[24];
    char syntax_globl[24];
    char syntax_local[24];
    char syntax_align[24];
    char syntax_comment[24];
} Description;

static Description desc;

static int find_resource(const char *name)
{
    int i;

    for (i = 0; i < desc.resource_count; ++i) {
        if (sl_cmp(desc.resources[i].name, name) == 0) {
            return i;
        }
    }
    die("unknown resource name '%s'", name);
    return -1;
}

static int find_opcode(const char *name)
{
    int i;

    for (i = 0; i < desc.opcode_count; ++i) {
        if (sl_cmp(desc.opcodes[i].name, name) == 0) {
            return i;
        }
    }
    die("unknown opcode name '%s'", name);
    return -1;
}

static int find_condition(const char *name)
{
    int i;

    for (i = 0; i < desc.condition_count; ++i) {
        if (sl_cmp(desc.conditions[i].name, name) == 0) {
            return i;
        }
    }
    die("unknown condition name '%s'", name);
    return -1;
}

/* --- name to value maps ------------------------------------------- */

static uint32_t abi_flag_value(const char *name, int line_number)
{
    if (sl_cmp(name, "STACK_POINTER") == 0) {
        return GEN_ABI_STACK_POINTER;
    }
    if (sl_cmp(name, "FRAME_POINTER") == 0) {
        return GEN_ABI_FRAME_POINTER;
    }
    if (sl_cmp(name, "RESERVED") == 0) {
        return GEN_ABI_RESERVED;
    }
    if (sl_cmp(name, "CALLER_CLOBBER") == 0) {
        return GEN_ABI_CALLER_CLOBBER;
    }
    if (sl_cmp(name, "CALLEE_PRESERVE") == 0) {
        return GEN_ABI_CALLEE_PRESERVE;
    }
    if (sl_cmp(name, "ARGUMENT") == 0) {
        return GEN_ABI_ARGUMENT;
    }
    if (sl_cmp(name, "RETURN") == 0) {
        return GEN_ABI_RETURN;
    }
    die("line %d: unknown ABI flag '%s'", line_number, name);
    return 0u;
}

static uint32_t flag_bit_value(const char *name, int line_number)
{
    if (sl_cmp(name, "CF") == 0) {
        return GEN_FLAG_CF;
    }
    if (sl_cmp(name, "PF") == 0) {
        return GEN_FLAG_PF;
    }
    if (sl_cmp(name, "AF") == 0) {
        return GEN_FLAG_AF;
    }
    if (sl_cmp(name, "ZF") == 0) {
        return GEN_FLAG_ZF;
    }
    if (sl_cmp(name, "SF") == 0) {
        return GEN_FLAG_SF;
    }
    if (sl_cmp(name, "OF") == 0) {
        return GEN_FLAG_OF;
    }
    die("line %d: unknown flag '%s'", line_number, name);
    return 0u;
}

static uint8_t control_value(const char *name, int line_number)
{
    if (sl_cmp(name, "NONE") == 0) {
        return (uint8_t)GEN_CTRL_NONE;
    }
    if (sl_cmp(name, "COND_BRANCH") == 0) {
        return (uint8_t)GEN_CTRL_COND_BRANCH;
    }
    if (sl_cmp(name, "BRANCH") == 0) {
        return (uint8_t)GEN_CTRL_BRANCH;
    }
    if (sl_cmp(name, "RETURN") == 0) {
        return (uint8_t)GEN_CTRL_RETURN;
    }
    die("line %d: unknown control kind '%s'", line_number, name);
    return 0u;
}

static uint16_t class_id_value(const char *name, int line_number)
{
    if (sl_cmp(name, "INT8") == 0) {
        return 0u;
    }
    if (sl_cmp(name, "INT16") == 0) {
        return 1u;
    }
    if (sl_cmp(name, "INT32") == 0) {
        return 2u;
    }
    if (sl_cmp(name, "INT64") == 0) {
        return 3u;
    }
    die("line %d: unknown register class '%s'", line_number, name);
    return 0u;
}

static const char *class_name(uint16_t class_id)
{
    static const char *const names[GEN_CLASS_COUNT] = {
        "INT8", "INT16", "INT32", "INT64"
    };

    return names[class_id];
}

static int semop_value(const char *name, int line_number)
{
    int i;

    for (i = 0; i < GEN_SEMOP_COUNT; ++i) {
        if (sl_cmp(GEN_SEMOP_NAMES[i], name) == 0) {
            return i;
        }
    }
    die("line %d: unknown semantic operation '%s'", line_number, name);
    return 0;
}

static int type_class_value(const char *name, int line_number)
{
    int i;

    for (i = 0; i < GEN_TYPE_COUNT; ++i) {
        if (sl_cmp(GEN_TYPE_NAMES[i], name) == 0) {
            return i;
        }
    }
    die("line %d: unknown type class '%s'", line_number, name);
    return 0;
}

static int slot_source_value(const char *name, int line_number)
{
    int i;

    for (i = 0; i < GEN_SOURCE_COUNT; ++i) {
        if (sl_cmp(GEN_SOURCE_NAMES[i], name) == 0) {
            return i;
        }
    }
    die("line %d: unknown recipe slot source '%s'", line_number, name);
    return 0;
}

static uint8_t loc_mask(const char *list, int line_number)
{
    char buf[64];
    char *items[MAX_LIST];
    int count;
    int i;
    uint8_t mask = 0u;

    if ((size_t)sl_len(list) >= sizeof(buf)) {
        die("line %d: location list too long", line_number);
    }
    sl_cpy(buf, list);
    count = split_list(buf, items, MAX_LIST);
    for (i = 0; i < count; ++i) {
        if (sl_cmp(items[i], "NONE") == 0) {
            continue;
        }
        if (sl_cmp(items[i], "REG") == 0) {
            mask |= GEN_LOC_REGISTER;
            continue;
        }
        if (sl_cmp(items[i], "MEM") == 0) {
            mask |= GEN_LOC_MEMORY;
            continue;
        }
        if (sl_cmp(items[i], "IMM") == 0) {
            mask |= GEN_LOC_IMMED;
            continue;
        }
        die("line %d: unknown location '%s'", line_number, items[i]);
    }
    return mask;
}

static uint16_t rule_flags_mask(const char *list, int line_number)
{
    char buf[96];
    char *items[MAX_LIST];
    int count;
    int i;
    uint16_t mask = 0u;

    if ((size_t)sl_len(list) >= sizeof(buf)) {
        die("line %d: flag list too long", line_number);
    }
    sl_cpy(buf, list);
    count = split_list(buf, items, MAX_LIST);
    for (i = 0; i < count; ++i) {
        if (sl_cmp(items[i], "IMM_B") == 0) {
            mask |= GEN_RULE_FLAG_IMM_B;
        } else if (sl_cmp(items[i], "IMM64") == 0) {
            mask |= GEN_RULE_FLAG_IMM64;
        } else if (sl_cmp(items[i], "WRITES_FLAGS") == 0) {
            mask |= GEN_RULE_FLAG_WRITES_FLAGS;
        } else if (sl_cmp(items[i], "COMMUTES") == 0) {
            mask |= GEN_RULE_FLAG_COMMUTES;
        } else if (sl_cmp(items[i], "SIGNED") == 0) {
            mask |= GEN_RULE_SIGNED;
        } else if (sl_cmp(items[i], "UNSIGNED") == 0) {
            mask |= GEN_RULE_UNSIGNED;
        } else {
            die("line %d: unknown rule flag '%s'", line_number, items[i]);
        }
    }
    return mask;
}

static uint32_t flag_list_mask(const char *list, int line_number)
{
    char buf[64];
    char *items[MAX_LIST];
    int count;
    int i;
    uint32_t mask = 0u;

    if ((size_t)sl_len(list) >= sizeof(buf)) {
        die("line %d: flag list too long", line_number);
    }
    sl_cpy(buf, list);
    count = split_list(buf, items, MAX_LIST);
    for (i = 0; i < count; ++i) {
        if (sl_cmp(items[i], "NONE") == 0) {
            continue;
        }
        mask |= flag_bit_value(items[i], line_number);
    }
    return mask;
}

/* Parses one slot specification: reg:<bits>|mem|imm:<class>. */
static void parse_slot(const char *spec, GenSlot *slot, int line_number)
{
    char buf[96];
    char *parts[MAX_LIST];
    int count;
    int i;

    slot->reg_mask = 0u;
    slot->mem = 0u;
    slot->imm = 0u;
    slot->imm_detail = DETAIL_NONE;

    if (sl_cmp(spec, "none") == 0) {
        return;
    }
    if ((size_t)sl_len(spec) >= sizeof(buf)) {
        die("line %d: slot specification too long", line_number);
    }
    sl_cpy(buf, spec);
    count = split_list_on(buf, parts, MAX_LIST, '|');
    for (i = 0; i < count; ++i) {
        if (sl_cmp(parts[i], "mem") == 0) {
            slot->mem = 1u;
        } else if (sl_ncmp(parts[i], "reg:", 4u) == 0) {
            char *widths[MAX_LIST];
            int width_count;
            int w;

            width_count = split_list(parts[i] + 4, widths, MAX_LIST);
            for (w = 0; w < width_count; ++w) {
                long bits = strtol(widths[w], NULL, 10);

                /* Bit i means class i, as pinned by
                 * src/target_x86_64.h: INT8 bit 0, INT16 bit 1,
                 * INT32 bit 2, INT64 bit 3. */
                switch (bits) {
                case 8:
                    slot->reg_mask |= 1u;
                    break;
                case 16:
                    slot->reg_mask |= 2u;
                    break;
                case 32:
                    slot->reg_mask |= 4u;
                    break;
                case 64:
                    slot->reg_mask |= 8u;
                    break;
                default:
                    die("line %d: bad register width %ld", line_number,
                        bits);
                }
            }
        } else if (sl_ncmp(parts[i], "imm:", 4u) == 0) {
            const char *range = parts[i] + 4;

            slot->imm = 1u;
            if (sl_cmp(range, "S8") == 0) {
                slot->imm_detail = DETAIL_S8;
            } else if (sl_cmp(range, "S16") == 0) {
                slot->imm_detail = DETAIL_S16;
            } else if (sl_cmp(range, "S32") == 0) {
                slot->imm_detail = DETAIL_S32;
            } else if (sl_cmp(range, "U32") == 0) {
                slot->imm_detail = DETAIL_U32;
            } else if (sl_cmp(range, "U64") == 0) {
                slot->imm_detail = DETAIL_U64;
            } else if (sl_cmp(range, "none") == 0) {
                slot->imm = 0u;
                slot->imm_detail = DETAIL_NONE;
            } else {
                die("line %d: unknown immediate range '%s'", line_number,
                    range);
            }
        } else {
            die("line %d: unknown slot part '%s'", line_number, parts[i]);
        }
    }
}

/* --- per file parsing ---------------------------------------------- */

static void parse_registers(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            GenResource *row;

            if (sl_cmp(line.keyword, "resource") != 0) {
                die("line %d: unexpected record '%s' in registers.def",
                    line_number, line.keyword);
            }
            if (desc.resource_count == MAX_RESOURCES) {
                die("too many resources");
            }
            row = &desc.resources[desc.resource_count];
            sl_mset(row, 0, sizeof(*row));
            row->id = (uint16_t)kv_int(&line, "id");
            if (row->id != (uint16_t)(desc.resource_count + 1)) {
                die("line %d: resource ids must be dense and start at 1",
                    line_number);
            }
            {
                const char *name = kv_get(&line, "name");

                if (sl_len(name) >= sizeof(row->name)) {
                    die("line %d: resource name too long", line_number);
                }
                sl_cpy(row->name, name);
            }
            row->family = (uint16_t)kv_int(&line, "family");
            row->bit_offset = (uint16_t)kv_int(&line, "offset");
            row->bit_width = (uint16_t)kv_int(&line, "bits");
            {
                char buf[64];
                char *items[MAX_LIST];
                int count;
                int i;
                const char *cls = kv_get(&line, "class");

                if (sl_len(cls) >= sizeof(buf)) {
                    die("line %d: class list too long", line_number);
                }
                sl_cpy(buf, cls);
                count = split_list(buf, items, MAX_LIST);
                if (count < 1 || count > 4) {
                    die("line %d: class list must have 1 to 4 entries",
                        line_number);
                }
                row->class_count = (uint8_t)count;
                for (i = 0; i < count; ++i) {
                    row->class_ids[i] =
                        (uint8_t)class_id_value(items[i], line_number);
                }
            }
            {
                char buf[128];
                char *items[MAX_LIST];
                int count;
                int i;

                const char *abi = kv_get(&line, "abi");
                if (sl_len(abi) >= sizeof(buf)) {
                    die("line %d: abi list too long", line_number);
                }
                sl_cpy(buf, abi);
                count = split_list(buf, items, MAX_LIST);
                for (i = 0; i < count; ++i) {
                    if (sl_cmp(items[i], "NONE") == 0) {
                        continue;
                    }
                    row->abi_flags |= abi_flag_value(items[i], line_number);
                }
            }
            ++desc.resource_count;
        }
        line_text = next_line(&scan);
    }
    free(copy);
}

static void parse_instructions(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            if (sl_cmp(line.keyword, "opcode") == 0) {
                GenOpcode *row;

                if (desc.opcode_count == MAX_OPCODES) {
                    die("too many opcodes");
                }
                row = &desc.opcodes[desc.opcode_count];
                sl_mset(row, 0, sizeof(*row));
                row->id = (uint16_t)kv_int(&line, "id");
                if (row->id !=
                    (uint16_t)(GEN_OP_FIRST + desc.opcode_count)) {
                    die("line %d: opcode ids must follow the header "
                        "order starting at %d", line_number,
                        GEN_OP_FIRST);
                }
                {
                    const char *name = kv_get(&line, "name");
                    const char *mnemonic = kv_get(&line, "mnemonic");

                    if (sl_len(name) >= sizeof(row->name) ||
                        sl_len(mnemonic) >= sizeof(row->mnemonic)) {
                        die("line %d: opcode name too long", line_number);
                    }
                    sl_cpy(row->name, name);
                    sl_cpy(row->mnemonic, mnemonic);
                }
                {
                    long operands = kv_int(&line, "operands");

                    if (operands < 0 || operands > 3) {
                        die("line %d: operand count out of range",
                            line_number);
                    }
                    row->operand_count = (uint8_t)operands;
                }
                row->cond_suffix = (uint8_t)kv_yes_no(&line, "cond_suffix");
                ++desc.opcode_count;
            } else if (sl_cmp(line.keyword, "condition") == 0) {
                GenCondition *row;

                if (desc.condition_count == MAX_CONDITIONS) {
                    die("too many conditions");
                }
                row = &desc.conditions[desc.condition_count];
                sl_mset(row, 0, sizeof(*row));
                row->id = (uint16_t)kv_int(&line, "id");
                if (row->id != (uint16_t)desc.condition_count) {
                    die("line %d: condition ids must be dense from 0",
                        line_number);
                }
                {
                    const char *name = kv_get(&line, "name");

                    if (sl_len(name) >= sizeof(row->name)) {
                        die("line %d: condition name too long",
                            line_number);
                    }
                    sl_cpy(row->name, name);
                }
                ++desc.condition_count;
            } else {
                die("line %d: unexpected record '%s' in instructions.def",
                    line_number, line.keyword);
            }
        }
        line_text = next_line(&scan);
    }
    free(copy);
}

static void parse_effects(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;
    int row = 0;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            int opcode_index;
            GenEffect *effect;

            if (sl_cmp(line.keyword, "effect") != 0) {
                die("line %d: unexpected record '%s' in effects.def",
                    line_number, line.keyword);
            }
            if (row == desc.opcode_count) {
                die("more effect rows than opcodes");
            }
            opcode_index = find_opcode(kv_get(&line, "opcode"));
            if (opcode_index != row) {
                die("line %d: effect rows must follow opcode order",
                    line_number);
            }
            effect = &desc.effects[row];
            sl_mset(effect, 0, sizeof(*effect));
            effect->opcode = desc.opcodes[row].id;
            effect->operand_count = desc.opcodes[row].operand_count;
            effect->control = control_value(kv_get(&line, "control"),
                                            line_number);
            effect->flags_read = flag_list_mask(kv_get(&line, "read"),
                                                line_number);
            effect->flags_defined = flag_list_mask(kv_get(&line, "defined"),
                                                   line_number);
            effect->flags_clobbered =
                flag_list_mask(kv_get(&line, "clobbered"), line_number);
            effect->may_trap = (uint8_t)kv_yes_no(&line, "trap");
            effect->observable = (uint8_t)kv_yes_no(&line, "observable");
            effect->deletable = (uint8_t)kv_yes_no(&line, "deletable");
            effect->barrier = (uint8_t)kv_yes_no(&line, "barrier");
            effect->defines_family = (uint8_t)kv_yes_no(&line,
                                                        "family_write");
            {
                char buf[128];
                char *items[MAX_LIST];
                int count;
                int i;
                const char *reads = kv_get(&line, "implicit_read");

                if (sl_len(reads) >= sizeof(buf)) {
                    die("line %d: implicit list too long", line_number);
                }
                sl_cpy(buf, reads);
                count = split_list(buf, items, MAX_LIST);
                for (i = 0; i < count; ++i) {
                    if (sl_cmp(items[i], "NONE") == 0) {
                        continue;
                    }
                    if (effect->implicit_read_count == 4) {
                        die("line %d: too many implicit reads",
                            line_number);
                    }
                    effect->implicit_read[effect->implicit_read_count++] =
                        desc.resources[find_resource(items[i])].id;
                }
            }
            {
                char buf[128];
                char *items[MAX_LIST];
                int count;
                int i;
                const char *writes = kv_get(&line, "implicit_write");

                if (sl_len(writes) >= sizeof(buf)) {
                    die("line %d: implicit list too long", line_number);
                }
                sl_cpy(buf, writes);
                count = split_list(buf, items, MAX_LIST);
                for (i = 0; i < count; ++i) {
                    if (sl_cmp(items[i], "NONE") == 0) {
                        continue;
                    }
                    if (effect->implicit_write_count == 4) {
                        die("line %d: too many implicit writes",
                            line_number);
                    }
                    effect->implicit_write[effect->implicit_write_count++] =
                        desc.resources[find_resource(items[i])].id;
                }
            }
            ++row;
        }
        line_text = next_line(&scan);
    }
    if (row != desc.opcode_count) {
        die("effects.def must carry one row per opcode");
    }
    free(copy);
}

static void parse_constraints(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;
    int row = 0;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            int opcode_index;
            int slot;

            if (sl_cmp(line.keyword, "constraint") != 0) {
                die("line %d: unexpected record '%s' in constraints.def",
                    line_number, line.keyword);
            }
            if (row == desc.opcode_count) {
                die("more constraint rows than opcodes");
            }
            opcode_index = find_opcode(kv_get(&line, "opcode"));
            if (opcode_index != row) {
                die("line %d: constraint rows must follow opcode order",
                    line_number);
            }
            for (slot = 0; slot < 3; ++slot) {
                char key[8];

                sprintf(key, "slot%d", slot);
                parse_slot(kv_get(&line, key), &desc.slots[row][slot],
                           line_number);
            }
            ++row;
        }
        line_text = next_line(&scan);
    }
    if (row != desc.opcode_count) {
        die("constraints.def must carry one row per opcode");
    }
    free(copy);
}

static void parse_rules(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;
    GenRule *rule = NULL;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            if (sl_cmp(line.keyword, "rule") == 0) {
                if (rule != NULL) {
                    die("line %d: rule record inside another rule",
                        line_number);
                }
                if (desc.rule_count == MAX_RULES) {
                    die("too many rules");
                }
                rule = &desc.rules[desc.rule_count];
                sl_mset(rule, 0, sizeof(*rule));
                rule->id = (uint16_t)desc.rule_count;
                rule->version = 1u;
                rule->op = (uint8_t)semop_value(kv_get(&line, "op"),
                                                line_number);
                rule->operand_a_type = (uint8_t)type_class_value(
                    kv_get(&line, "a_type"), line_number);
                rule->operand_b_type = (uint8_t)type_class_value(
                    kv_get(&line, "b_type"), line_number);
                rule->result_type = (uint8_t)type_class_value(
                    kv_get(&line, "result_type"), line_number);
                rule->operand_a_locs =
                    loc_mask(kv_get(&line, "a_locs"), line_number);
                rule->operand_b_locs =
                    loc_mask(kv_get(&line, "b_locs"), line_number);
                rule->flags =
                    rule_flags_mask(kv_get(&line, "flags"), line_number);
                {
                    long width = kv_int(&line, "width");

                    if (width < 0 || width > 8) {
                        die("line %d: result width out of range",
                            line_number);
                    }
                    rule->result_width = (uint8_t)width;
                }
                {
                    const char *res = kv_get(&line, "res");

                    if (sl_cmp(res, "none") == 0) {
                        rule->result_resource = 0u;
                    } else {
                        rule->result_resource =
                            desc.resources[find_resource(res)].id;
                    }
                }
                {
                    long cost = kv_int(&line, "cost");

                    if (cost < 0 || cost > 0xffffL) {
                        die("line %d: cost out of range", line_number);
                    }
                    rule->cost = (uint32_t)cost;
                }
            } else if (sl_cmp(line.keyword, "step") == 0) {
                GenStep *step;

                if (rule == NULL) {
                    die("line %d: step outside a rule", line_number);
                }
                if (rule->recipe_len == GEN_RECIPE_MAX_STEPS) {
                    die("line %d: more than %d steps", line_number,
                        GEN_RECIPE_MAX_STEPS);
                }
                step = &rule->recipe[rule->recipe_len];
                sl_mset(step, 0, sizeof(*step));
                step->opcode =
                    desc.opcodes[find_opcode(kv_get(&line, "op"))].id;
                {
                    const char *cond = kv_get(&line, "cond");

                    if (sl_cmp(cond, "none") == 0) {
                        step->condition = 0u;
                    } else {
                        step->condition =
                            (uint8_t)find_condition(cond);
                    }
                }
                {
                    char slots_buf[96];
                    char widths_buf[32];
                    char res_buf[96];
                    char *items[MAX_LIST];
                    int count;
                    int i;

                    const char *slots = kv_get(&line, "slots");
                    const char *widths = kv_get(&line, "widths");
                    const char *res = kv_get(&line, "res");

                    if (sl_len(slots) >= sizeof(slots_buf) ||
                        sl_len(widths) >= sizeof(widths_buf) ||
                        sl_len(res) >= sizeof(res_buf)) {
                        die("line %d: step list too long", line_number);
                    }
                    sl_cpy(slots_buf, slots);
                    sl_cpy(widths_buf, widths);
                    sl_cpy(res_buf, res);

                    if (sl_cmp(slots_buf, "NONE") == 0) {
                        count = 0;
                    } else {
                        count = split_list(slots_buf, items, MAX_LIST);
                    }
                    if (count > 3) {
                        die("line %d: more than three slots", line_number);
                    }
                    step->operand_count = (uint8_t)count;
                    for (i = 0; i < count; ++i) {
                        step->sources[i] =
                            (uint8_t)slot_source_value(items[i],
                                                       line_number);
                    }
                    if (count != 0) {
                        int width_count;
                        int res_count;

                        width_count =
                            split_list(widths_buf, items, MAX_LIST);
                        if (width_count != count) {
                            die("line %d: widths must match slots",
                                line_number);
                        }
                        for (i = 0; i < count; ++i) {
                            long w = strtol(items[i], NULL, 10);

                            if (w < 0 || w > 8) {
                                die("line %d: bad slot width", line_number);
                            }
                            step->widths[i] = (uint8_t)w;
                        }
                        res_count = split_list(res_buf, items, MAX_LIST);
                        if (res_count != count) {
                            die("line %d: res must match slots",
                                line_number);
                        }
                        for (i = 0; i < count; ++i) {
                            if (sl_cmp(items[i], "none") == 0) {
                                step->operand_resources[i] = 0u;
                            } else {
                                step->operand_resources[i] =
                                    desc.resources[find_resource(
                                        items[i])].id;
                            }
                        }
                    }
                }
                rule->recipe_len = (uint8_t)(rule->recipe_len + 1u);
            } else if (sl_cmp(line.keyword, "end") == 0) {
                if (rule == NULL) {
                    die("line %d: end outside a rule", line_number);
                }
                if (rule->recipe_len == 0u) {
                    die("line %d: rule with no steps", line_number);
                }
                ++desc.rule_count;
                rule = NULL;
            } else {
                die("line %d: unexpected record '%s' in "
                    "selector_rules.def", line_number, line.keyword);
            }
        }
        line_text = next_line(&scan);
    }
    if (rule != NULL) {
        die("unterminated rule record at end of selector_rules.def");
    }
    free(copy);
}

static void parse_costs(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;
    int seen_move = 0;
    int seen_spill = 0;
    int seen_reload = 0;
    int seen_clobber = 0;

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            if (sl_cmp(line.keyword, "move") == 0) {
                desc.cost_move = (uint32_t)kv_int(&line, line.keyword);
                seen_move = 1;
            } else if (sl_cmp(line.keyword, "spill") == 0) {
                desc.cost_spill = (uint32_t)kv_int(&line, line.keyword);
                seen_spill = 1;
            } else if (sl_cmp(line.keyword, "reload") == 0) {
                desc.cost_reload = (uint32_t)kv_int(&line, line.keyword);
                seen_reload = 1;
            } else if (sl_cmp(line.keyword, "call_clobber") == 0) {
                desc.cost_call_clobber =
                    (uint32_t)kv_int(&line, line.keyword);
                seen_clobber = 1;
            } else {
                die("line %d: unexpected record '%s' in "
                    "allocation_costs.def", line_number, line.keyword);
            }
        }
        line_text = next_line(&scan);
    }
    free(copy);
    if (!seen_move || !seen_spill || !seen_reload || !seen_clobber) {
        die("allocation_costs.def must define all four costs");
    }
}

static int width_index(long width)
{
    switch (width) {
    case 8:
        return 0;
    case 4:
        return 1;
    case 2:
        return 2;
    case 1:
        return 3;
    default:
        return -1;
    }
}

static void parse_abi(const char *text)
{
    char *copy = xmalloc(sl_len(text) + 1u);
    char *line_text;
    char *scan;
    int line_number = 0;
    int seen_arg[4] = { 0, 0, 0, 0 };
    int seen_ret[4] = { 0, 0, 0, 0 };

    sl_cpy(copy, text);
    scan = copy;
    line_text = next_line(&scan);
    while (line_text != NULL) {
        Line line;

        ++line_number;
        if (parse_line(line_text, line_number, &line) != 0) {
            if (sl_cmp(line.keyword, "argseq") == 0) {
                long width = kv_int(&line, "width");
                int index = width_index(width);
                char buf[128];
                char *items[MAX_LIST];
                int count;
                int i;

                if (index < 0) {
                    die("line %d: unsupported argseq width %ld",
                        line_number, width);
                }
                if (seen_arg[index]) {
                    die("line %d: duplicate argseq for width %ld",
                        line_number, width);
                }
                seen_arg[index] = 1;
                {
                    const char *regs = kv_get(&line, "regs");

                    if (sl_len(regs) >= sizeof(buf)) {
                        die("line %d: register list too long",
                            line_number);
                    }
                    sl_cpy(buf, regs);
                    count = split_list(buf, items, MAX_LIST);
                }
                if (count != 6) {
                    die("line %d: argseq must list six registers",
                        line_number);
                }
                for (i = 0; i < 6; ++i) {
                    desc.argseq[index][i] =
                        desc.resources[find_resource(items[i])].id;
                }
            } else if (sl_cmp(line.keyword, "return") == 0) {
                long width = kv_int(&line, "width");
                int index = width_index(width);

                if (index < 0) {
                    die("line %d: unsupported return width %ld",
                        line_number, width);
                }
                if (seen_ret[index]) {
                    die("line %d: duplicate return for width %ld",
                        line_number, width);
                }
                seen_ret[index] = 1;
                desc.retseq[index] =
                    desc.resources[find_resource(kv_get(&line, "reg"))].id;
            } else if (sl_cmp(line.keyword, "frame_base") == 0) {
                desc.frame_base =
                    desc.resources[find_resource(kv_get(&line,
                                                        line.keyword))].id;
            } else if (sl_cmp(line.keyword, "stack_pointer") == 0) {
                desc.stack_pointer =
                    desc.resources[find_resource(kv_get(&line,
                                                        line.keyword))].id;
            } else if (sl_cmp(line.keyword, "spill_size") == 0) {
                desc.spill_size = (uint16_t)kv_int(&line, line.keyword);
            } else if (sl_cmp(line.keyword, "spill_align") == 0) {
                desc.spill_align = (uint16_t)kv_int(&line, line.keyword);
            } else if (sl_cmp(line.keyword, "name") == 0) {
                const char *name = kv_get(&line, line.keyword);

                if (sl_len(name) >= sizeof(desc.target_name)) {
                    die("line %d: target name too long", line_number);
                }
                sl_cpy(desc.target_name, name);
            } else if (sl_cmp(line.keyword, "syntax_intel") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_intel)) {
                    die("line %d: syntax_intel too long", line_number);
                }
                sl_cpy(desc.syntax_intel, v);
            } else if (sl_cmp(line.keyword, "syntax_text") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_text)) {
                    die("line %d: syntax_text too long", line_number);
                }
                sl_cpy(desc.syntax_text, v);
            } else if (sl_cmp(line.keyword, "syntax_globl") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_globl)) {
                    die("line %d: syntax_globl too long", line_number);
                }
                sl_cpy(desc.syntax_globl, v);
            } else if (sl_cmp(line.keyword, "syntax_local") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_local)) {
                    die("line %d: syntax_local too long", line_number);
                }
                sl_cpy(desc.syntax_local, v);
            } else if (sl_cmp(line.keyword, "syntax_align") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_align)) {
                    die("line %d: syntax_align too long", line_number);
                }
                sl_cpy(desc.syntax_align, v);
            } else if (sl_cmp(line.keyword, "syntax_comment") == 0) {
                const char *v = kv_get(&line, line.keyword);

                if (sl_len(v) >= sizeof(desc.syntax_comment)) {
                    die("line %d: syntax_comment too long", line_number);
                }
                sl_cpy(desc.syntax_comment, v);
            } else {
                die("line %d: unexpected record '%s' in abi_sysv.def",
                    line_number, line.keyword);
            }
        }
        line_text = next_line(&scan);
    }
    free(copy);
    for (int i = 0; i < 4; ++i) {
        if (!seen_arg[i] || !seen_ret[i]) {
            die("abi_sysv.def must describe widths 8, 4, 2, and 1");
        }
    }
    if (desc.target_name[0] == '\0' || desc.syntax_intel[0] == '\0') {
        die("abi_sysv.def must define the target name and syntax");
    }
}

/*
 * Splits a list in place on the given separator. The terminator
 * test must read the ORIGINAL character: the separator is
 * overwritten with NUL first, and re-reading the overwritten byte
 * ends the scan after the first field (the defect that dropped the
 * mem and imm parts of every constraints.def slot).
 */
static int split_list_on(char *value, char *items[], int max_items,
                         char separator)
{
    int count = 0;
    char *cursor = value;
    size_t len = sl_len(value);
    size_t i;

    for (i = 0; i <= len; ++i) {
        if (value[i] == separator || value[i] == '\0') {
            int at_end = (value[i] == '\0');

            value[i] = '\0';
            if (count == max_items) {
                die("list too long: %s", value);
            }
            items[count++] = cursor;
            cursor = value + i + 1u;
            if (at_end) {
                break;
            }
        }
    }
    return count;
}

static uint32_t fnv1a_update(uint32_t hash, const char *data, size_t len)
{
    size_t i;

    for (i = 0; i < len; ++i) {
        hash ^= (uint32_t)(unsigned char)data[i];
        hash *= 16777619u;
    }
    return hash;
}

/*
 * Canonicalizes one .def file: strips # comments and trailing
 * whitespace and drops empty lines. Returns a malloc'd buffer with
 * each kept line terminated by a single newline. out_len receives
 * the canonical length. A '#' inside a quoted value is data, not a
 * comment (the assembly comment prefix is itself a '#').
 */
static char *canonicalize_file(const char *path, size_t *out_len)
{
    size_t raw_len;
    char *text = read_file(path, &raw_len);
    char *out = xmalloc(raw_len + 2u);
    char *cursor = text;
    char *write_cursor = out;
    static const char whitespace[] = " \t\r";

    while (*cursor != '\0') {
        char *line_end = sl_find(cursor, '\n');
        char *hash;
        char *end;
        size_t len;
        int had_newline = (line_end != NULL);

        if (line_end == NULL) {
            line_end = cursor + sl_len(cursor);
        } else {
            *line_end = '\0';
        }
        hash = NULL;
        {
            char *scan = cursor;
            int in_quote = 0;

            while (scan < line_end) {
                if (*scan == '"') {
                    in_quote = !in_quote;
                } else if (*scan == '#' && in_quote == 0) {
                    hash = scan;
                    break;
                }
                ++scan;
            }
        }
        end = (hash != NULL) ? hash : line_end;
        while (end > cursor && sl_in_set(whitespace, end[-1])) {
            --end;
        }
        *end = '\0';
        len = sl_len(cursor);
        if (len != 0u) {
            sl_mcpy(write_cursor, cursor, len);
            write_cursor += len;
            *write_cursor = '\n';
            ++write_cursor;
        }
        if (!had_newline) {
            break;
        }
        cursor = line_end + 1;
    }
    *write_cursor = '\0';
    free(text);
    *out_len = (size_t)(write_cursor - out);
    return out;
}

/* --- validation against the frozen header -------------------------- */

static void validate_description(void)
{
    int i;
    int j;

    /* Resources: dense ids from 1, families are self rooted, views
     * sit inside the family width, and ABI flags agree per family. */
    if (desc.resource_count != GEN_RESOURCE_COUNT) {
        die("resource count %d does not match src/target_x86_64.h "
            "(expected %d)", desc.resource_count, GEN_RESOURCE_COUNT);
    }
    for (i = 0; i < desc.resource_count; ++i) {
        const GenResource *row = &desc.resources[i];

        if (row->id != (uint16_t)(i + 1)) {
            die("resource row %d has id %u", i, row->id);
        }
        if (row->family == 0u ||
            row->family > (uint16_t)desc.resource_count) {
            die("resource %s references unknown family %u", row->name,
                row->family);
        }
        if (desc.resources[row->family - 1u].family != row->family) {
            die("family %u is not a self rooted family view",
                row->family);
        }
        if ((uint32_t)row->bit_offset + (uint32_t)row->bit_width >
            desc.resources[row->family - 1u].bit_width) {
            die("resource %s exceeds its family width", row->name);
        }
        if (row->bit_width == 0u || row->bit_width > 64u) {
            die("resource %s has width %u bits", row->name,
                row->bit_width);
        }
        if (row->abi_flags !=
            desc.resources[row->family - 1u].abi_flags) {
            die("resource %s disagrees with its family ABI flags",
                row->name);
        }
        if (row->class_count == 0u || row->class_count > 4u) {
            die("resource %s has class count %u", row->name,
                row->class_count);
        }
        for (j = 0; j < (int)row->class_count; ++j) {
            if (row->class_ids[j] >= GEN_CLASS_COUNT) {
                die("resource %s has unknown class id", row->name);
            }
        }
        if ((row->abi_flags & GEN_ABI_CALLEE_PRESERVE) != 0u &&
            (row->abi_flags & GEN_ABI_CALLER_CLOBBER) != 0u) {
            die("resource %s is both callee preserved and caller "
                "clobbered", row->name);
        }
    }

    /* Opcodes and conditions pinned by the header. */
    if (desc.opcode_count != GEN_OP_COUNT) {
        die("opcode count %d does not match src/target_x86_64.h",
            desc.opcode_count);
    }
    if (desc.opcodes[0].id != GEN_OP_FIRST ||
        desc.opcodes[desc.opcode_count - 1].id != GEN_OP_LAST) {
        die("opcode ids do not span %d to %d", GEN_OP_FIRST,
            GEN_OP_LAST);
    }
    if (desc.condition_count != GEN_CONDITION_COUNT) {
        die("condition count %d does not match src/target_x86_64.h",
            desc.condition_count);
    }

    /* Rules: schema checks the runtime validator repeats. */
    for (i = 0; i < desc.rule_count; ++i) {
        const GenRule *rule = &desc.rules[i];

        if (rule->id != (uint16_t)i) {
            die("rule %d has id %u", i, rule->id);
        }
        if ((rule->flags & (GEN_RULE_SIGNED | GEN_RULE_UNSIGNED)) == 0u) {
            die("rule %d carries no signedness flag", i);
        }
        if (rule->recipe_len == 0u ||
            rule->recipe_len > GEN_RECIPE_MAX_STEPS) {
            die("rule %d has recipe length %u", i, rule->recipe_len);
        }
        if (rule->result_resource != 0u &&
            rule->result_resource > (uint16_t)desc.resource_count) {
            die("rule %d result resource does not exist", i);
        }
        for (j = 0; j < (int)rule->recipe_len; ++j) {
            const GenStep *step = &rule->recipe[j];
            int k;
            int found = 0;

            for (k = 0; k < desc.opcode_count; ++k) {
                if (desc.opcodes[k].id == step->opcode) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                die("rule %d step %d references unknown opcode %u", i,
                    j, step->opcode);
            }
            if (step->condition >= (uint8_t)desc.condition_count) {
                die("rule %d step %d condition out of range", i, j);
            }
            for (k = 0; k < (int)step->operand_count; ++k) {
                if (step->sources[k] >= GEN_SOURCE_COUNT) {
                    die("rule %d step %d has an unknown slot source",
                        i, j);
                }
                if (step->sources[k] == 11 /* FIXED */ &&
                    step->operand_resources[k] == 0u) {
                    die("rule %d step %d has a fixed slot without a "
                        "resource", i, j);
                }
                if (step->operand_resources[k] != 0u &&
                    step->operand_resources[k] >
                        (uint16_t)desc.resource_count) {
                    die("rule %d step %d references unknown resource",
                        i, j);
                }
            }
        }
    }

    /* The M5 profile must cover every semantic operation: the
     * selector depends on it (design 5.6.7 failure behavior). */
    {
        int op;

        for (op = 0; op < GEN_SEMOP_COUNT; ++op) {
            int found = 0;

            for (i = 0; i < desc.rule_count; ++i) {
                if ((int)desc.rules[i].op == op) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                die("no rule covers semantic operation %s (%d)",
                    GEN_SEMOP_NAMES[op], op);
            }
        }
    }

    /* ABI sequences: existing resources of the right width and
     * class; frame and stack roles; spill geometry. */
    {
        static const long widths[4] = { 8, 4, 2, 1 };
        int w;

        for (w = 0; w < 4; ++w) {
            uint16_t want_bits = (uint16_t)(widths[w] * 8);

            for (i = 0; i < 6; ++i) {
                const GenResource *row =
                    &desc.resources[desc.argseq[w][i] - 1u];

                if (row->bit_width != want_bits) {
                    die("argument sequence width mismatch at %s",
                        row->name);
                }
            }
            if (desc.resources[desc.retseq[w] - 1u].bit_width !=
                want_bits) {
                die("return resource width mismatch");
            }
        }
    }
    if ((desc.resources[desc.frame_base - 1u].abi_flags &
         GEN_ABI_FRAME_POINTER) == 0u) {
        die("frame base is not marked FRAME_POINTER");
    }
    if ((desc.resources[desc.stack_pointer - 1u].abi_flags &
         (GEN_ABI_STACK_POINTER | GEN_ABI_RESERVED)) !=
        (GEN_ABI_STACK_POINTER | GEN_ABI_RESERVED)) {
        die("stack pointer is not marked STACK_POINTER and RESERVED");
    }
    if (desc.spill_size == 0u || desc.spill_align == 0u ||
        desc.spill_size % desc.spill_align != 0u ||
        (uint32_t)desc.spill_size > GEN_SPILL_SIZE_MAX) {
        die("spill geometry is not sane");
    }
}

/* --- emission helpers ---------------------------------------------- */

static void emit_string_literal(FILE *out, const char *text)
{
    const char *cursor;

    fputc('"', out);
    for (cursor = text; *cursor != '\0'; ++cursor) {
        if (*cursor == '"') {
            fputs("\\\"", out);
        } else {
            fputc(*cursor, out);
        }
    }
    fputc('"', out);
}

static void emit_rule_flags(FILE *out, uint16_t flags)
{
    int first = 1;

    fputs("(uint16_t)(", out);
    if ((flags & GEN_RULE_FLAG_IMM_B) != 0u) {
        fputs("SC_RULE_FLAG_IMM_B", out);
        first = 0;
    }
    if ((flags & GEN_RULE_FLAG_IMM64) != 0u) {
        if (!first) {
            fputs(" | ", out);
        }
        fputs("SC_RULE_FLAG_IMM64", out);
        first = 0;
    }
    if ((flags & GEN_RULE_FLAG_WRITES_FLAGS) != 0u) {
        if (!first) {
            fputs(" | ", out);
        }
        fputs("SC_RULE_FLAG_WRITES_FLAGS", out);
        first = 0;
    }
    if ((flags & GEN_RULE_FLAG_COMMUTES) != 0u) {
        if (!first) {
            fputs(" | ", out);
        }
        fputs("SC_RULE_FLAG_COMMUTES", out);
        first = 0;
    }
    if ((flags & GEN_RULE_SIGNED) != 0u) {
        if (!first) {
            fputs(" | ", out);
        }
        fputs("SC_X86_64_RULE_FLAG_SIGNED", out);
        first = 0;
    }
    if ((flags & GEN_RULE_UNSIGNED) != 0u) {
        if (!first) {
            fputs(" | ", out);
        }
        fputs("SC_X86_64_RULE_FLAG_UNSIGNED", out);
        first = 0;
    }
    if (first) {
        fputc('0', out);
    }
    fputc(')', out);
}

/* Returns the full SC_ enum spelling for one semantic op index. */
static const char *semop_name(int value)
{
    static const char *const names[GEN_SEMOP_COUNT] = {
        "SC_SEMOP_MOVE", "SC_SEMOP_LOAD", "SC_SEMOP_STORE",
        "SC_SEMOP_ADD", "SC_SEMOP_SUB", "SC_SEMOP_MUL", "SC_SEMOP_DIV",
        "SC_SEMOP_MOD", "SC_SEMOP_AND", "SC_SEMOP_OR", "SC_SEMOP_XOR",
        "SC_SEMOP_NOT", "SC_SEMOP_NEG", "SC_SEMOP_SHL", "SC_SEMOP_SHR",
        "SC_SEMOP_SAR", "SC_SEMOP_CMP_LT", "SC_SEMOP_CMP_GT",
        "SC_SEMOP_CMP_LE", "SC_SEMOP_CMP_GE", "SC_SEMOP_CMP_EQ",
        "SC_SEMOP_CMP_NE", "SC_SEMOP_BRANCH", "SC_SEMOP_JUMP",
    };

    if (value < 0 || value >= GEN_SEMOP_COUNT) {
        die("unknown semantic op value %d", value);
    }
    return names[value];
}

/* Returns the full SC_ enum spelling for one type class index. */
static const char *type_class_name(int value)
{
    static const char *const names[GEN_TYPE_COUNT] = {
        "SC_RULE_TYPE_ANY_INT", "SC_RULE_TYPE_INT1", "SC_RULE_TYPE_INT8",
        "SC_RULE_TYPE_INT16", "SC_RULE_TYPE_INT32", "SC_RULE_TYPE_INT64",
        "SC_RULE_TYPE_BOOL", "SC_RULE_TYPE_PTR",
    };

    if (value < 0 || value >= GEN_TYPE_COUNT) {
        die("unknown type class value %d", value);
    }
    return names[value];
}

/* Returns the full SC_ enum spelling for one recipe source index. */
static const char *recipe_source_name(int value)
{
    static const char *const names[GEN_SOURCE_COUNT] = {
        "SC_RECIPE_OPERAND_NONE", "SC_RECIPE_OPERAND_A",
        "SC_RECIPE_OPERAND_B", "SC_RECIPE_OPERAND_RESULT",
        "SC_RECIPE_OPERAND_RESULT_W1", "SC_RECIPE_OPERAND_RESULT_W2",
        "SC_RECIPE_OPERAND_RESULT_W4", "SC_RECIPE_OPERAND_RESULT_W8",
        "SC_RECIPE_OPERAND_IMM", "SC_RECIPE_OPERAND_MEM_A",
        "SC_RECIPE_OPERAND_MEM_R", "SC_RECIPE_OPERAND_FIXED",
        "SC_RECIPE_OPERAND_LABEL",
    };

    if (value < 0 || value >= GEN_SOURCE_COUNT) {
        die("unknown recipe source value %d", value);
    }
    return names[value];
}

/* Returns the full SC_ enum spelling for one opcode id. */
static const char *opcode_enum_name(uint16_t id)
{
    static const char *const names[GEN_OP_COUNT] = {
        "SC_OP_MOV", "SC_OP_MOVSX", "SC_OP_MOVZX", "SC_OP_ADD",
        "SC_OP_SUB", "SC_OP_IMUL", "SC_OP_IDIV", "SC_OP_DIV",
        "SC_OP_CQO", "SC_OP_CDQ", "SC_OP_AND", "SC_OP_OR", "SC_OP_XOR",
        "SC_OP_NOT", "SC_OP_NEG", "SC_OP_SHL", "SC_OP_SAR", "SC_OP_SHR",
        "SC_OP_CMP", "SC_OP_TEST", "SC_OP_SETCC", "SC_OP_JCC",
        "SC_OP_JMP",
    };

    if (id < GEN_OP_FIRST || id > GEN_OP_LAST) {
        die("unknown opcode id %u", id);
    }
    return names[id - GEN_OP_FIRST];
}

/* Emits the C operator expression for one ABI flag mask. */
static void emit_abi_mask(FILE *out, uint32_t flags)
{
    static const struct {
        uint32_t bit;
        const char *name;
    } table[7] = {
        { GEN_ABI_STACK_POINTER, "SC_TARGET_ABI_STACK_POINTER" },
        { GEN_ABI_FRAME_POINTER, "SC_TARGET_ABI_FRAME_POINTER" },
        { GEN_ABI_RESERVED, "SC_TARGET_ABI_RESERVED" },
        { GEN_ABI_CALLER_CLOBBER, "SC_TARGET_ABI_CALLER_CLOBBER" },
        { GEN_ABI_CALLEE_PRESERVE, "SC_TARGET_ABI_CALLEE_PRESERVE" },
        { GEN_ABI_ARGUMENT, "SC_TARGET_ABI_ARGUMENT" },
        { GEN_ABI_RETURN, "SC_TARGET_ABI_RETURN" },
    };
    size_t i;
    int first = 1;

    if (flags == 0u) {
        fputs("0u", out);
        return;
    }
    fputs("(uint32_t)(", out);
    for (i = 0; i < 7u; ++i) {
        if ((flags & table[i].bit) != 0u) {
            if (!first) {
                fputs(" | ", out);
            }
            fputs(table[i].name, out);
            first = 0;
        }
    }
    fputc(')', out);
}

/* --- emission: src/target_x86_64.c --------------------------------- */

static void emit_c(const char *out_root, uint32_t fingerprint)
{
    char path[512];
    FILE *out;
    int i;
    int j;
    int k;

    sprintf(path, "%s/src/target_x86_64.c", out_root);
    out = fopen(path, "wb");
    if (out == NULL) {
        die("cannot write %s", path);
    }

    fputs(
"/*\n"
" * x86-64 System V target description tables (design sections 5.2,\n"
" * 5.5.2, 5.6.2, 9.2; milestone M5.1).\n"
" *\n"
" * GENERATED FILE. Produced by targets/gen_target_tables.c from the\n"
" * seven definition files under targets/x86_64. Do not edit by hand:\n"
" * edit the .def files and regenerate (scripts/verify_generated_\n"
" * targets.sh fails CI when this file drifts). The same generator\n"
" * emits proof/generated/x86_64_target_description.lean and\n"
" * targets/x86_64/tables.md from the same source.\n"
" *\n"
" * Description fingerprint: 0x", out);
    fprintf(out, "%08x", fingerprint);
    fputs(
"\n"
" * (32 bit FNV-1a over the canonicalized .def contents; the\n"
" * runtime test recomputes it over the .def files).\n"
" *\n"
" * Module boundary: this file owns the compiled in data only. It\n"
" * defines every table declared by src/target_x86_64.h plus the\n"
" * sibling tables documented below; src/target.c owns the accessors\n"
" * and the design 9.11 validation. No logic lives here.\n"
" *\n"
" * Sibling tables beyond the frozen header declarations:\n"
" *   sc_gen_x86_64_imm_ranges[]        per opcode and slot, the\n"
" *                                     immediate range projected onto\n"
" *                                     the frozen SC_ImmRange enum\n"
" *   sc_gen_x86_64_imm_range_detail[]  the exact range class:\n"
" *                                     0 none, 1 S8, 2 S16, 3 S32,\n"
" *                                     4 U32, 5 U64 (S8 and S16 have\n"
" *                                     no frozen enum member and\n"
" *                                     project to S32; see\n"
" *                                     targets/x86_64/constraints.def)\n"
" *   sc_gen_x86_64_implicit_uses[][4]  implicit resources read per\n"
" *                                     opcode, 0 terminated\n"
" *   sc_gen_x86_64_implicit_defs[][4]  implicit resources written per\n"
" *                                     opcode, 0 terminated\n"
" *   sc_gen_x86_64_asm_*               assembly syntax profile for\n"
" *                                     the writer (design 5.3)\n"
" *\n"
" * Rule signedness vocabulary (documented in targets/x86_64/README.md\n"
" * and beyond the four bits frozen in src/target.h): bit 4 SIGNED,\n"
" * bit 5 UNSIGNED. Every rule carries at least one; the selector\n"
" * matches the operation signedness through them.\n"
" *\n"
" * Storage: const static data, no dynamic storage, no stdio, no\n"
" * allocation. The table sizes and the identity contract of\n"
" * src/target_x86_64.h are enforced three ways: the arrays carry\n"
" * explicit bounds from the header enums (an extra row fails to\n"
" * compile), the static asserts at the end of this file pin the\n"
" * counts, the vocabulary values, and the fingerprint, and the\n"
" * generator plus the design 9.11 runtime validator in src/target.c\n"
" * pin the id order.\n"
" */\n", out);
    fputs(
"\n"
"#include \"target_x86_64.h\"\n"
"\n"
"/* For the SC_CTRL_* and SC_FLAG_* vocabulary pins below. */\n"
"#include \"instruction_effects.h\"\n"
"\n"
"#include <stddef.h>\n"
"\n"
"#define SC_X86_64_RULE_FLAG_SIGNED   ((uint16_t)1u << 4)\n"
"#define SC_X86_64_RULE_FLAG_UNSIGNED ((uint16_t)1u << 5)\n"
"\n"
"/* Vocabulary pins: the generator carries frozen identity values as\n"
" * local copies; these asserts fail the build when a copy drifts\n"
" * from the header (design 9.2: one source of truth, checked\n"
" * agreement). */\n"
"static_assert(sizeof(SC_Operand) == 24u, \"SC_Operand layout changed\");\n"
"static_assert(sizeof(SC_Instruction) == 88u,\n"
"              \"SC_Instruction layout changed\");\n"
"static_assert(SC_OP_MOV == 256u,\n"
"              \"first target opcode id is not 256\");\n"
"static_assert(SC_OP_JMP == 278u,\n"
"              \"last target opcode id is not 278\");\n"
"static_assert((SC_OP_X86_64_LAST - SC_OP_MOV) == 23u,\n"
"              \"target opcode count is not 23\");\n"
"static_assert(SC_RES_X86_64_COUNT == 69u,\n"
"              \"target resource count is not 69\");\n"
"static_assert(SC_CLASS_X86_64_COUNT == 4u,\n"
"              \"register class count is not 4\");\n"
"static_assert(SC_COND_X86_64_COUNT == 10u,\n"
"              \"condition count is not 10\");\n"
"static_assert(SC_SEMOP_COUNT == 24,\n"
"              \"semantic op count is not 24\");\n"
"static_assert(SC_SEMOP_JUMP == 23,\n"
"              \"semantic op order drifted\");\n"
"static_assert(SC_RULE_TYPE_PTR == 7,\n"
"              \"rule type class order drifted\");\n"
"static_assert(SC_RECIPE_OPERAND_LABEL == 12,\n"
"              \"recipe source order drifted\");\n"
"static_assert(SC_RECIPE_MAX_STEPS == 4,\n"
"              \"recipe step bound is not 4\");\n"
"static_assert(SC_IMM_RANGE_U64 == 3,\n"
"              \"immediate range order drifted\");\n"
"static_assert(SC_CTRL_RETURN == 3,\n"
"              \"control kind order drifted\");\n"
"static_assert(SC_FLAG_OF == 32u,\n"
"              \"flag bit assignment drifted\");\n"
"static_assert(SC_TARGET_ABI_RETURN == 64u,\n"
"              \"ABI flag bit assignment drifted\");\n"
"static_assert(SC_RULE_FLAG_COMMUTES == 8u,\n"
"              \"rule flag bit assignment drifted\");\n"
"static_assert(SC_RULE_LOC_IMMED == 4u,\n"
"              \"rule location bit assignment drifted\");\n"
"\n", out);

    fprintf(out, "#define SC_GEN_X86_64_FINGERPRINT 0x%08xu\n\n",
            fingerprint);

    /* Resource table. */
    fputs("const SC_GenResource\n"
          "    sc_gen_x86_64_resources[SC_RES_X86_64_COUNT - 1u] = {\n",
          out);
    for (i = 0; i < desc.resource_count; ++i) {
        const GenResource *row = &desc.resources[i];

        fprintf(out,
                "    { .name = \"%s\", .id = %uu, .family = %uu,\n"
                "      .bit_offset = %uu, .bit_width = %uu,\n"
                "      .abi_flags = ",
                row->name, row->id, row->family, row->bit_offset,
                row->bit_width);
        emit_abi_mask(out, row->abi_flags);
        fputs(",\n"
              "      .class_count = ", out);
        fprintf(out, "%uu, .class_ids = { ", row->class_count);
        for (j = 0; j < (int)row->class_count; ++j) {
            fprintf(out, "%s%uu", j == 0 ? "" : ", ",
                    row->class_ids[j]);
        }
        fputs(" } },\n", out);
    }
    fputs("};\n\n", out);
    fputs("const uint16_t sc_gen_x86_64_resource_count =\n"
          "    (uint16_t)(sizeof sc_gen_x86_64_resources\n"
          "              / sizeof sc_gen_x86_64_resources[0]);\n\n",
          out);

    /* Opcode effect table. The explicit bound pins the opcode count
     * to the header enum: an extra row fails to compile. */
    fputs("const SC_GenOpcodeEffect\n"
          "    sc_gen_x86_64_opcode_effects[SC_OP_X86_64_LAST - SC_OP_MOV]"
          " = {\n",
          out);
    for (i = 0; i < desc.opcode_count; ++i) {
        const GenEffect *effect = &desc.effects[i];

        fprintf(out,
                "    { .opcode = %s, .operand_count = %uu,\n"
                "      .control = %uu, .flags_read = %uu,\n"
                "      .flags_defined = %uu, .flags_clobbered = %uu,\n"
                "      .mem_flags = 0u, .mem_width = 0u,\n"
                "      .may_trap = %s, .observable = %s,\n"
                "      .deletable = %s, .barrier = %s,\n"
                "      .defines_family = %s },\n",
                opcode_enum_name(effect->opcode), effect->operand_count,
                effect->control, effect->flags_read, effect->flags_defined,
                effect->flags_clobbered,
                effect->may_trap ? "true" : "false",
                effect->observable ? "true" : "false",
                effect->deletable ? "true" : "false",
                effect->barrier ? "true" : "false",
                effect->defines_family ? "true" : "false");
    }
    fputs("};\n"
          "const uint16_t sc_gen_x86_64_opcode_effect_count =\n"
          "    (uint16_t)(sizeof sc_gen_x86_64_opcode_effects\n"
          "              / sizeof sc_gen_x86_64_opcode_effects[0]);\n"
          "\n", out);

    /* Implicit resource tables. */
    fputs("const uint16_t sc_gen_x86_64_implicit_uses[][4] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        const GenEffect *effect = &desc.effects[i];

        fputs("    { ", out);
        for (j = 0; j < 4; ++j) {
            if (j < effect->implicit_read_count) {
                fprintf(out, "%uu",
                        effect->implicit_read[j]);
            } else {
                fputs("0u", out);
            }
            fputs(j == 3 ? "" : ", ", out);
        }
        fputs(" },\n", out);
    }
    fputs("};\n\n", out);
    fputs("const uint16_t sc_gen_x86_64_implicit_defs[][4] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        const GenEffect *effect = &desc.effects[i];

        fputs("    { ", out);
        for (j = 0; j < 4; ++j) {
            if (j < effect->implicit_write_count) {
                fprintf(out, "%uu", effect->implicit_write[j]);
            } else {
                fputs("0u", out);
            }
            fputs(j == 3 ? "" : ", ", out);
        }
        fputs(" },\n", out);
    }
    fputs("};\n\n", out);

    /* Rules. */
    fputs("const SC_SelectorRule sc_gen_x86_64_rules[] = {\n", out);
    for (i = 0; i < desc.rule_count; ++i) {
        const GenRule *rule = &desc.rules[i];

        fprintf(out,
                "    { .id = %uu, .version = 1u, .op = %s,\n"
                "      .flags = ",
                rule->id, semop_name((int)rule->op));
        emit_rule_flags(out, rule->flags);
        fprintf(out,
                ",\n"
                "      .result_type = %s,\n"
                "      .operand_a_type = %s, .operand_b_type = %s,\n"
                "      .operand_a_locs = %uu, .operand_b_locs = %uu,\n"
                "      .result_width = %uu, .result_resource = %uu,\n"
                "      .recipe_len = %uu,\n"
                "      .recipe = {\n",
                type_class_name((int)rule->result_type),
                type_class_name((int)rule->operand_a_type),
                type_class_name((int)rule->operand_b_type),
                rule->operand_a_locs, rule->operand_b_locs,
                rule->result_width, rule->result_resource,
                rule->recipe_len);
        for (j = 0; j < (int)rule->recipe_len; ++j) {
            const GenStep *step = &rule->recipe[j];

            fprintf(out,
                    "        { .opcode = %s, .condition = %uu,\n"
                    "          .operand_count = %uu,\n"
                    "          .sources = {",
                    opcode_enum_name(step->opcode), step->condition,
                    step->operand_count);
            for (k = 0; k < 3; ++k) {
                if (k < (int)step->operand_count) {
                    fprintf(out, " %s",
                            recipe_source_name(step->sources[k]));
                } else {
                    fputs(" SC_RECIPE_OPERAND_NONE", out);
                }
                fputs(k == 2 ? "" : ",", out);
            }
            fputs(" },\n          .widths = {", out);
            for (k = 0; k < 3; ++k) {
                fprintf(out, " %uu",
                        (k < (int)step->operand_count) ? step->widths[k]
                                                       : 0u);
                fputs(k == 2 ? "" : ",", out);
            }
            fputs(" },\n          .operand_resources = {", out);
            for (k = 0; k < 3; ++k) {
                fprintf(out, " %uu",
                        (k < (int)step->operand_count)
                            ? step->operand_resources[k]
                            : 0u);
                fputs(k == 2 ? "" : ",", out);
            }
            fprintf(out, " } }%s\n", j == (int)rule->recipe_len - 1
                                           ? ""
                                           : ",");
        }
        fprintf(out,
                "      },\n"
                "      .cost = %uu },\n",
                rule->cost);
    }
    fputs("};\n"
          "const uint16_t sc_gen_x86_64_rule_count =\n"
          "    (uint16_t)(sizeof sc_gen_x86_64_rules\n"
          "              / sizeof sc_gen_x86_64_rules[0]);\n\n", out);

    /* Class names and conditions. */
    fputs("const char *const sc_gen_x86_64_class_names["
          "SC_CLASS_X86_64_COUNT] = {\n", out);
    for (i = 0; i < GEN_CLASS_COUNT; ++i) {
        fprintf(out, "    \"%s\"%s\n", class_name((uint16_t)i),
                i == GEN_CLASS_COUNT - 1 ? "" : ",");
    }
    fputs("};\n\n", out);
    fputs("const char *const\n"
          "    sc_gen_x86_64_conditions[SC_COND_X86_64_COUNT] = {\n",
          out);
    for (i = 0; i < desc.condition_count; ++i) {
        fprintf(out, "    \"%s\"%s\n", desc.conditions[i].name,
                i == desc.condition_count - 1 ? "" : ",");
    }
    fputs("};\n\n", out);

    /* Mnemonics. */
    fputs("const char *const sc_gen_x86_64_mnemonics[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    \"%s\"%s\n", desc.opcodes[i].mnemonic,
                i == desc.opcode_count - 1 ? "" : ",");
    }
    fputs("};\n\n", out);
    fputs("const uint8_t sc_gen_x86_64_mnemonic_condition[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    %uu%s\n",
                desc.opcodes[i].cond_suffix,
                i == desc.opcode_count - 1 ? "" : ",");
    }
    fputs("};\n\n", out);

    /* Constraints. Register masks: bit i = class i, as pinned by
     * src/target_x86_64.h (INT8 bit 0, INT16 bit 1, INT32 bit 2,
     * INT64 bit 3). */
    fputs("/* Register acceptance is a class bit mask, as pinned by\n"
          " * src/target_x86_64.h: bit 0 = INT8, bit 1 = INT16,\n"
          " * bit 2 = INT32, bit 3 = INT64. Indexed by\n"
          " * (opcode - SC_OP_MOV) * 3 + slot.\n"
          " */\n", out);
    fputs("const uint8_t sc_gen_x86_64_accepts_register[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    %uu, %uu, %uu,\n", desc.slots[i][0].reg_mask,
                desc.slots[i][1].reg_mask, desc.slots[i][2].reg_mask);
    }
    fputs("};\n\n", out);
    fputs("const uint8_t sc_gen_x86_64_accepts_memory[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    %uu, %uu, %uu,\n", desc.slots[i][0].mem,
                desc.slots[i][1].mem, desc.slots[i][2].mem);
    }
    fputs("};\n\n", out);
    fputs("const uint8_t sc_gen_x86_64_accepts_immediate[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    %uu, %uu, %uu,\n", desc.slots[i][0].imm,
                desc.slots[i][1].imm, desc.slots[i][2].imm);
    }
    fputs("};\n\n", out);

    /* Immediate ranges: frozen projection and exact detail. */
    fputs("const uint8_t sc_gen_x86_64_imm_ranges[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        uint8_t frozen[3];

        for (j = 0; j < 3; ++j) {
            switch (desc.slots[i][j].imm_detail) {
            case DETAIL_S8:
            case DETAIL_S16:
            case DETAIL_S32:
                frozen[j] = (uint8_t)GEN_IMM_RANGE_S32;
                break;
            case DETAIL_U32:
                frozen[j] = (uint8_t)GEN_IMM_RANGE_U32;
                break;
            case DETAIL_U64:
                frozen[j] = (uint8_t)GEN_IMM_RANGE_U64;
                break;
            default:
                frozen[j] = (uint8_t)GEN_IMM_RANGE_NONE;
                break;
            }
        }
        fprintf(out, "    %uu, %uu, %uu,\n", frozen[0], frozen[1],
                frozen[2]);
    }
    fputs("};\n\n", out);
    fputs("/* Exact immediate range classes: 0 none, 1 S8, 2 S16,\n"
          " * 3 S32, 4 U32, 5 U64. */\n", out);
    fputs("const uint8_t sc_gen_x86_64_imm_range_detail[] = {\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "    %uu, %uu, %uu,\n", desc.slots[i][0].imm_detail,
                desc.slots[i][1].imm_detail, desc.slots[i][2].imm_detail);
    }
    fputs("};\n\n", out);

    /* ABI sequences and frame facts. */
    fputs("const uint16_t sc_gen_x86_64_argseq64[6] = { ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%uu%s ", desc.argseq[0][i], i == 5 ? "" : ",");
    }
    fputs("};\n", out);
    fputs("const uint16_t sc_gen_x86_64_argseq32[6] = { ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%uu%s ", desc.argseq[1][i], i == 5 ? "" : ",");
    }
    fputs("};\n", out);
    fputs("const uint16_t sc_gen_x86_64_argseq16[6] = { ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%uu%s ", desc.argseq[2][i], i == 5 ? "" : ",");
    }
    fputs("};\n", out);
    fputs("const uint16_t sc_gen_x86_64_argseq8[6] = { ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%uu%s ", desc.argseq[3][i], i == 5 ? "" : ",");
    }
    fputs("};\n", out);
    fprintf(out,
            "const uint16_t sc_gen_x86_64_ret64 = %uu;\n"
            "const uint16_t sc_gen_x86_64_ret32 = %uu;\n"
            "const uint16_t sc_gen_x86_64_ret16 = %uu;\n"
            "const uint16_t sc_gen_x86_64_ret8 = %uu;\n"
            "const uint16_t sc_gen_x86_64_frame_base = %uu;\n"
            "const uint16_t sc_gen_x86_64_stack_pointer = %uu;\n"
            "const uint16_t sc_gen_x86_64_spill_size_8 = %uu;\n"
            "const uint16_t sc_gen_x86_64_spill_align_8 = %uu;\n\n",
            desc.retseq[0], desc.retseq[1], desc.retseq[2], desc.retseq[3],
            desc.frame_base, desc.stack_pointer, desc.spill_size,
            desc.spill_align);

    /* Costs, name, fingerprint, syntax profile. */
    fprintf(out,
            "const uint32_t sc_gen_x86_64_cost_move = %uu;\n"
            "const uint32_t sc_gen_x86_64_cost_spill = %uu;\n"
            "const uint32_t sc_gen_x86_64_cost_reload = %uu;\n"
            "const uint32_t sc_gen_x86_64_cost_call_clobber = %uu;\n\n",
            desc.cost_move, desc.cost_spill, desc.cost_reload,
            desc.cost_call_clobber);
    fputs("const char sc_gen_x86_64_name[] = ", out);
    emit_string_literal(out, desc.target_name);
    fputs(";\n\n", out);
    fputs("const uint32_t sc_gen_x86_64_fingerprint =\n"
          "    SC_GEN_X86_64_FINGERPRINT;\n\n",
          out);
    fputs("const char *const sc_gen_x86_64_asm_intel = ", out);
    emit_string_literal(out, desc.syntax_intel);
    fputs(";\n", out);
    fputs("const char *const sc_gen_x86_64_asm_text = ", out);
    emit_string_literal(out, desc.syntax_text);
    fputs(";\n", out);
    fputs("const char *const sc_gen_x86_64_asm_globl = ", out);
    emit_string_literal(out, desc.syntax_globl);
    fputs(";\n", out);
    fputs("const char *const sc_gen_x86_64_asm_local = ", out);
    emit_string_literal(out, desc.syntax_local);
    fputs(";\n", out);
    fputs("const char *const sc_gen_x86_64_asm_align = ", out);
    emit_string_literal(out, desc.syntax_align);
    fputs(";\n", out);
    fputs("const char *const sc_gen_x86_64_asm_comment = ", out);
    emit_string_literal(out, desc.syntax_comment);
    fputs(";\n\n", out);

    /* Closing static assertions: table sizes against the header
     * identity contract, and the fingerprint macro against the
     * generator's value (the runtime test recomputes the hash over
     * the .def files and compares it to the compiled in constant). */
    fputs("static_assert((sizeof sc_gen_x86_64_resources\n"
          "              / sizeof sc_gen_x86_64_resources[0])\n"
          "              == (SC_RES_X86_64_COUNT - 1u),\n"
          "              \"resource table drifted from the header\");\n"
          "static_assert((sizeof sc_gen_x86_64_opcode_effects\n"
          "              / sizeof sc_gen_x86_64_opcode_effects[0])\n"
          "              == (SC_OP_X86_64_LAST - SC_OP_MOV),\n"
          "              \"opcode table drifted from the header\");\n"
          "static_assert((sizeof sc_gen_x86_64_rules\n"
          "              / sizeof sc_gen_x86_64_rules[0]) == ", out);
    fprintf(out, "%du,\n"
          "              \"rule table drifted\");\n"
          "static_assert((sizeof sc_gen_x86_64_conditions\n"
          "              / sizeof sc_gen_x86_64_conditions[0])\n"
          "              == SC_COND_X86_64_COUNT,\n"
          "              \"condition table drifted from the header\");\n"
          "static_assert((sizeof sc_gen_x86_64_class_names\n"
          "              / sizeof sc_gen_x86_64_class_names[0])\n"
          "              == SC_CLASS_X86_64_COUNT,\n"
          "              \"class table drifted from the header\");\n"
          "static_assert((sizeof sc_gen_x86_64_mnemonics\n"
          "              / sizeof sc_gen_x86_64_mnemonics[0])\n"
          "              == (SC_OP_X86_64_LAST - SC_OP_MOV),\n"
          "              \"mnemonic table drifted from the header\");\n"
          "static_assert(SC_GEN_X86_64_FINGERPRINT == 0x",
            desc.rule_count);
    fprintf(out, "%08xu,\n"
          "              \"description fingerprint drifted\");\n"
          "static_assert(SC_GEN_X86_64_FINGERPRINT != 0u,\n"
          "              \"description fingerprint is zero\");\n",
            fingerprint);

    fclose(out);
}

/* --- emission: Lean ------------------------------------------------ */

static void emit_lean(const char *out_root, uint32_t fingerprint)
{
    char path[512];
    FILE *out;
    int i;
    int j;
    int k;

    sprintf(path, "%s/proof/generated/x86_64_target_description.lean",
            out_root);
    out = fopen(path, "wb");
    if (out == NULL) {
        die("cannot write %s", path);
    }

    fputs("/- Generated by targets/gen_target_tables.c from the seven\n"
          "   definition files under targets/x86_64. Do not edit by\n"
          "   hand: edit the .def files and regenerate. Fingerprint\n"
          "   0x", out);
    fprintf(out, "%08x", fingerprint);
    fputs(" (32 bit FNV-1a over the canonicalized .def contents).\n"
          "   Declarative metadata for the proof stack (design\n"
          "   section 9.2): resources as bit ranges, register classes,\n"
          "   opcode effects, selector rules with stable identities,\n"
          "   the ABI profile, and the fingerprint constant. Enum\n"
          "   valued fields carry the numeric values of the frozen\n"
          "   enums of src/target.h and src/target_x86_64.h. -/\n\n"
          "namespace spaceyc.x86_64\n\n", out);
    fprintf(out, "def fingerprint : Nat := 0x%08x\n\n", fingerprint);

    fputs("structure ResourceView where\n"
          "  name : String\n"
          "  id : Nat\n"
          "  family : Nat\n"
          "  bitOffset : Nat\n"
          "  bitWidth : Nat\n"
          "  classNames : List String\n"
          "  abiFlags : Nat\n\n", out);
    fputs("def resources : List ResourceView :=\n", out);
    for (i = 0; i < desc.resource_count; ++i) {
        const GenResource *row = &desc.resources[i];

        fprintf(out,
                "  { name := \"%s\", id := %u, family := %u,\n"
                "    bitOffset := %u, bitWidth := %u, classNames := [ ",
                row->name, row->id, row->family, row->bit_offset,
                row->bit_width);
        for (j = 0; j < (int)row->class_count; ++j) {
            fprintf(out, "%s\"%s\"", j == 0 ? "" : ", ",
                    class_name(row->class_ids[j]));
        }
        fprintf(out, " ],\n"
                "    abiFlags := %u }%s\n",
                row->abi_flags, i == desc.resource_count - 1 ? "" : ",");
    }
    fputs("\nstructure RegisterClass where\n"
          "  name : String\n"
          "  members : List Nat\n\n", out);
    fputs("def classes : List RegisterClass :=\n", out);
    for (i = 0; i < GEN_CLASS_COUNT; ++i) {
        int first = 1;

        fprintf(out, "  { name := \"%s\", members := [ ",
                class_name((uint16_t)i));
        for (j = 0; j < desc.resource_count; ++j) {
            int c;
            int member = 0;

            for (c = 0; c < (int)desc.resources[j].class_count; ++c) {
                if ((int)desc.resources[j].class_ids[c] == i) {
                    member = 1;
                    break;
                }
            }
            if (member != 0) {
                if (!first) {
                    fputs(", ", out);
                }
                fprintf(out, "%u", desc.resources[j].id);
                first = 0;
            }
        }
        fprintf(out, " ] }%s\n", i == GEN_CLASS_COUNT - 1 ? "" : ",");
    }
    fputs("\nstructure OpcodeEffect where\n"
          "  name : String\n"
          "  id : Nat\n"
          "  control : String\n"
          "  flagsRead : Nat\n"
          "  flagsDefined : Nat\n"
          "  flagsClobbered : Nat\n"
          "  mayTrap : Bool\n"
          "  observable : Bool\n"
          "  deletable : Bool\n"
          "  definesFamily : Bool\n"
          "  implicitUses : List Nat\n"
          "  implicitDefs : List Nat\n\n", out);
    fputs("def opcodeEffects : List OpcodeEffect :=\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        const GenEffect *effect = &desc.effects[i];
        const char *control;

        switch (effect->control) {
        case GEN_CTRL_NONE: control = "NONE"; break;
        case GEN_CTRL_COND_BRANCH: control = "COND_BRANCH"; break;
        case GEN_CTRL_BRANCH: control = "BRANCH"; break;
        default: control = "RETURN"; break;
        }
        fprintf(out,
                "  { name := \"%s\", id := %u, control := \"%s\",\n"
                "    flagsRead := %u, flagsDefined := %u,\n"
                "    flagsClobbered := %u, mayTrap := %s,\n"
                "    observable := %s, deletable := %s,\n"
                "    definesFamily := %s, implicitUses := [ ",
                desc.opcodes[i].name, effect->opcode, control,
                effect->flags_read, effect->flags_defined,
                effect->flags_clobbered,
                effect->may_trap ? "true" : "false",
                effect->observable ? "true" : "false",
                effect->deletable ? "true" : "false",
                effect->defines_family ? "true" : "false");
        for (j = 0; j < effect->implicit_read_count; ++j) {
            fprintf(out, "%s%u", j == 0 ? "" : ", ",
                    effect->implicit_read[j]);
        }
        fputs(" ], implicitDefs := [ ", out);
        for (j = 0; j < effect->implicit_write_count; ++j) {
            fprintf(out, "%s%u", j == 0 ? "" : ", ",
                    effect->implicit_write[j]);
        }
        fprintf(out, " ] }%s\n", i == desc.opcode_count - 1 ? "" : ",");
    }
    fputs("\ndef conditions : List (Prod Nat String) :=\n"
          "  [ ", out);
    for (i = 0; i < desc.condition_count; ++i) {
        fprintf(out, "(%u, \"%s\")%s", desc.conditions[i].id,
                desc.conditions[i].name,
                i == desc.condition_count - 1 ? "" : ", ");
    }
    fputs(" ]\n\n", out);
    fputs("\nstructure RecipeStep where\n"
          "  opcode : Nat\n"
          "  condition : Nat\n"
          "  sources : List Nat\n"
          "  widths : List Nat\n"
          "  resources : List Nat\n\n", out);
    fputs("structure SelectorRule where\n"
          "  id : Nat\n"
          "  op : String\n"
          "  flags : Nat\n"
          "  resultResource : Nat\n"
          "  cost : Nat\n"
          "  recipe : List RecipeStep\n\n", out);
    fputs("def rules : List SelectorRule :=\n", out);
    for (i = 0; i < desc.rule_count; ++i) {
        const GenRule *rule = &desc.rules[i];

        fprintf(out,
                "  { id := %u, op := \"%s\", flags := %u,\n"
                "    resultResource := %u, cost := %u, recipe :=\n"
                "    [ ",
                rule->id, GEN_SEMOP_NAMES[rule->op],
                rule->flags, rule->result_resource, rule->cost);
        for (j = 0; j < (int)rule->recipe_len; ++j) {
            const GenStep *step = &rule->recipe[j];

            fprintf(out,
                    "%s{ opcode := %u, condition := %u, sources := [ ",
                    j == 0 ? "" : ",\n      ", step->opcode,
                    step->condition);
            for (k = 0; k < (int)step->operand_count; ++k) {
                fprintf(out, "%s%u", k == 0 ? "" : ", ",
                        step->sources[k]);
            }
            fputs(" ], widths := [ ", out);
            for (k = 0; k < (int)step->operand_count; ++k) {
                fprintf(out, "%s%u", k == 0 ? "" : ", ",
                        step->widths[k]);
            }
            fputs(" ], resources := [ ", out);
            for (k = 0; k < (int)step->operand_count; ++k) {
                fprintf(out, "%s%u", k == 0 ? "" : ", ",
                        step->operand_resources[k]);
            }
            fputs(" ] }", out);
        }
        fprintf(out, " ] }%s\n", i == desc.rule_count - 1 ? "" : ",");
    }
    fputs("\ndef argumentSequence : List (Prod Nat (List Nat)) :=\n"
          "  [ (8, [ ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%u%s ", desc.argseq[0][i], i == 5 ? "" : ",");
    }
    fputs("]), (4, [ ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%u%s ", desc.argseq[1][i], i == 5 ? "" : ",");
    }
    fputs("]), (2, [ ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%u%s ", desc.argseq[2][i], i == 5 ? "" : ",");
    }
    fputs("]), (1, [ ", out);
    for (i = 0; i < 6; ++i) {
        fprintf(out, "%u%s ", desc.argseq[3][i], i == 5 ? "" : ",");
    }
    fputs("]) ]\n"
          "\ndef returnSequence : List (Prod Nat Nat) :=\n"
          "  [ ", out);
    fprintf(out, "(8, %u), (4, %u), (2, %u), (1, %u) ]\n",
            desc.retseq[0], desc.retseq[1], desc.retseq[2], desc.retseq[3]);
    fprintf(out,
            "\ndef frameBase : Nat := %u\n"
            "def stackPointer : Nat := %u\n"
            "def spillSize : Nat := %u\n"
            "def spillAlignment : Nat := %u\n"
            "\ndef allocationCosts : Prod Nat (Prod Nat (Prod Nat Nat)) :=\n"
            "  (%u, %u, %u, %u)\n"
            "\nend spaceyc.x86_64\n",
            desc.frame_base, desc.stack_pointer, desc.spill_size,
            desc.spill_align, desc.cost_move, desc.cost_spill,
            desc.cost_reload, desc.cost_call_clobber);
    fclose(out);
}

/* --- emission: tables.md ------------------------------------------- */

static void emit_md(const char *out_root, uint32_t fingerprint)
{
    char path[512];
    FILE *out;
    int i;
    int j;
    int k;

    sprintf(path, "%s/targets/x86_64/tables.md", out_root);
    out = fopen(path, "wb");
    if (out == NULL) {
        die("cannot write %s", path);
    }

    fputs("# x86-64 target description tables\n\n"
          "Generated review document for the machine readable x86-64\n"
          "System V target description. Produced by\n"
          "`targets/gen_target_tables.c` from the seven `.def` files in\n"
          "this directory; do not edit by hand. The description\n"
          "fingerprint is 0x", out);
    fprintf(out, "%08x", fingerprint);
    fputs(" (32 bit FNV-1a over the canonicalized `.def` contents).\n"
          "The same fingerprint is compiled into\n"
          "`src/target_x86_64.c` and recorded in\n"
          "`proof/generated/x86_64_target_description.lean`.\n"
          "`scripts/verify_generated_targets.sh` regenerates all three\n"
          "artifacts and fails on any difference.\n\n", out);

    fputs("## Resources\n\n"
          "One row per register view. The 64 bit views are the family\n"
          "roots. ABI flags are identical across the views of one\n"
          "family.\n\n"
          "| Id | Name | Family | Bit offset | Bits | Class | ABI flags |\n"
          "| ---: | --- | ---: | ---: | ---: | --- | --- |\n", out);
    for (i = 0; i < desc.resource_count; ++i) {
        const GenResource *row = &desc.resources[i];

        fprintf(out, "| %u | %s | %u | %u | %u |", row->id,
                row->name, row->family, row->bit_offset, row->bit_width);
        for (j = 0; j < (int)row->class_count; ++j) {
            fprintf(out, "%s%s", j == 0 ? " " : ",",
                    class_name(row->class_ids[j]));
        }
        fputs(" |", out);
        if ((row->abi_flags & GEN_ABI_STACK_POINTER) != 0u) {
            fputs(" STACK_POINTER", out);
        }
        if ((row->abi_flags & GEN_ABI_FRAME_POINTER) != 0u) {
            fputs(" FRAME_POINTER", out);
        }
        if ((row->abi_flags & GEN_ABI_RESERVED) != 0u) {
            fputs(" RESERVED", out);
        }
        if ((row->abi_flags & GEN_ABI_CALLER_CLOBBER) != 0u) {
            fputs(" CALLER_CLOBBER", out);
        }
        if ((row->abi_flags & GEN_ABI_CALLEE_PRESERVE) != 0u) {
            fputs(" CALLEE_PRESERVE", out);
        }
        if ((row->abi_flags & GEN_ABI_ARGUMENT) != 0u) {
            fputs(" ARGUMENT", out);
        }
        if ((row->abi_flags & GEN_ABI_RETURN) != 0u) {
            fputs(" RETURN", out);
        }
        if (row->abi_flags == 0u) {
            fputs(" none", out);
        }
        fputs(" |\n", out);
    }

    fputs("\n## Register classes\n\n"
          "Class members are enumerated in resource order.\n\n", out);
    for (i = 0; i < GEN_CLASS_COUNT; ++i) {
        int first = 1;

        fprintf(out, "- %s:", class_name((uint16_t)i));
        for (j = 0; j < desc.resource_count; ++j) {
            int c;
            int member = 0;

            for (c = 0; c < (int)desc.resources[j].class_count; ++c) {
                if ((int)desc.resources[j].class_ids[c] == i) {
                    member = 1;
                    break;
                }
            }
            if (member != 0) {
                fprintf(out, "%s %s", first ? "" : ",",
                        desc.resources[j].name);
                first = 0;
            }
        }
        fputs("\n", out);
    }

    fputs("\n## Opcode effects\n\n"
          "Flags: CF PF AF ZF SF OF. The variable shift forms read CL\n"
          "through the register source operand; the effect decoder\n"
          "resolves that read, so it is not an implicit table entry.\n"
          "`Deletable` marks the register forms; the decoder clears it\n"
          "for forms with memory operands.\n\n"
          "| Opcode | Id | Mnemonic | Operands | Control | Reads |"
          " Defined | Clobbered | Trap | Deletable | Family write |"
          " Implicit uses | Implicit defs |\n"
          "| --- | ---: | --- | ---: | --- | --- | --- | --- | --- |"
          " --- | --- | --- | --- |\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        const GenEffect *effect = &desc.effects[i];
        static const uint32_t bits[6] = {
            GEN_FLAG_CF, GEN_FLAG_PF, GEN_FLAG_AF, GEN_FLAG_ZF,
            GEN_FLAG_SF, GEN_FLAG_OF
        };
        static const char *const names[6] = { "CF", "PF", "AF", "ZF",
                                              "SF", "OF" };
        const char *control;

        switch (effect->control) {
        case GEN_CTRL_NONE: control = "NONE"; break;
        case GEN_CTRL_COND_BRANCH: control = "COND_BRANCH"; break;
        case GEN_CTRL_BRANCH: control = "BRANCH"; break;
        default: control = "RETURN"; break;
        }
        fprintf(out, "| %s | %u | %s%s | %u | %s |", desc.opcodes[i].name,
                effect->opcode, desc.opcodes[i].mnemonic,
                desc.opcodes[i].cond_suffix ? " +cc" : "",
                effect->operand_count, control);
        for (j = 0; j < 6; ++j) {
            if ((effect->flags_read & bits[j]) != 0u) {
                fprintf(out, " %s", names[j]);
            }
        }
        fputs(" |", out);
        for (j = 0; j < 6; ++j) {
            if ((effect->flags_defined & bits[j]) != 0u) {
                fprintf(out, " %s", names[j]);
            }
        }
        fputs(" |", out);
        for (j = 0; j < 6; ++j) {
            if ((effect->flags_clobbered & bits[j]) != 0u) {
                fprintf(out, " %s", names[j]);
            }
        }
        fprintf(out, " | %s | %s | %s |", effect->may_trap ? "yes" : "no",
                effect->deletable ? "yes" : "no",
                effect->defines_family ? "yes" : "no");
        for (j = 0; j < effect->implicit_read_count; ++j) {
            fprintf(out, " %s",
                    desc.resources[effect->implicit_read[j] - 1u].name);
        }
        fputs(" |", out);
        for (j = 0; j < effect->implicit_write_count; ++j) {
            fprintf(out, " %s",
                    desc.resources[effect->implicit_write[j] - 1u].name);
        }
        fputs(" |\n", out);
    }

    fputs("\n## Operand constraints\n\n"
          "Register acceptance lists the bit widths the opcode can\n"
          "encode; the exact width pair of one form is a rule fact.\n"
          "Immediate range classes are the exact encodable ranges.\n\n"
          "| Opcode | Slot 0 | Slot 1 | Slot 2 |\n"
          "| --- | --- | --- | --- |\n", out);
    for (i = 0; i < desc.opcode_count; ++i) {
        fprintf(out, "| %s |", desc.opcodes[i].name);
        for (j = 0; j < 3; ++j) {
            const GenSlot *slot = &desc.slots[i][j];
            int first = 1;

            if (j > 0) {
                fputs(" |", out);
            }
            if (slot->reg_mask != 0u) {
                fputs(" reg:", out);
                if ((slot->reg_mask & 1u) != 0u) {
                    fputs("8", out);
                    first = 0;
                }
                if ((slot->reg_mask & 2u) != 0u) {
                    fprintf(out, "%s16", first ? "" : ",");
                    first = 0;
                }
                if ((slot->reg_mask & 4u) != 0u) {
                    fprintf(out, "%s32", first ? "" : ",");
                    first = 0;
                }
                if ((slot->reg_mask & 8u) != 0u) {
                    fprintf(out, "%s64", first ? "" : ",");
                }
            }
            if (slot->mem != 0u) {
                fputs(" mem", out);
            }
            if (slot->imm != 0u) {
                static const char *const range_names[6] = {
                    "none", "S8", "S16", "S32", "U32", "U64"
                };

                fprintf(out, " imm:%s", range_names[slot->imm_detail]);
            }
            if (slot->reg_mask == 0u && slot->mem == 0u &&
                slot->imm == 0u) {
                fputs(" none", out);
            }
        }
        fputs(" |\n", out);
    }

    fputs("\n## Conditions\n\n"
          "| Index | Name |\n| ---: | --- |\n", out);
    for (i = 0; i < desc.condition_count; ++i) {
        fprintf(out, "| %u | %s |\n", desc.conditions[i].id,
                desc.conditions[i].name);
    }

    fputs("\n## Selector rules\n\n"
          "Rule order is identity: the row position is the stable rule\n"
          "id, and rules are only ever appended. Flags: `I` = IMM_B,\n"
          "`64` = IMM64, `W` = WRITES_FLAGS, `C` = COMMUTES, `S` =\n"
          "SIGNED, `U` = UNSIGNED. Slot sources: `A`, `B`, `R` =\n"
          "RESULT, `R1` = RESULT_W1, `IM` = IMM, `MA` = MEM_A, `MR` =\n"
          "MEM_R, `F` = FIXED, `L` = LABEL.\n\n"
          "| Id | Op | A type | B type | Result | A locs | B locs |"
          " Flags | Width | Result resource | Cost | Recipe |\n"
          "| ---: | --- | --- | --- | --- | --- | --- | --- | ---: |"
          " --- | ---: | --- |\n", out);
    for (i = 0; i < desc.rule_count; ++i) {
        const GenRule *rule = &desc.rules[i];

        static const struct {
            uint8_t bit;
            char name;
        } loc_bits[3] = {
            { GEN_LOC_REGISTER, 'R' },
            { GEN_LOC_MEMORY, 'M' },
            { GEN_LOC_IMMED, 'I' },
        };

        fprintf(out, "| %u | %s | %s | %s | %s |",
                rule->id, GEN_SEMOP_NAMES[rule->op],
                GEN_TYPE_NAMES[rule->operand_a_type],
                GEN_TYPE_NAMES[rule->operand_b_type],
                GEN_TYPE_NAMES[rule->result_type]);
        for (j = 0; j < 3; ++j) {
            if ((rule->operand_a_locs & loc_bits[j].bit) != 0u) {
                fputc(loc_bits[j].name, out);
            }
        }
        fputs(" |", out);
        for (j = 0; j < 3; ++j) {
            if ((rule->operand_b_locs & loc_bits[j].bit) != 0u) {
                fputc(loc_bits[j].name, out);
            }
        }
        fputs(" |", out);
        if ((rule->flags & GEN_RULE_FLAG_IMM_B) != 0u) {
            fputs(" I", out);
        }
        if ((rule->flags & GEN_RULE_FLAG_IMM64) != 0u) {
            fputs(" 64", out);
        }
        if ((rule->flags & GEN_RULE_FLAG_WRITES_FLAGS) != 0u) {
            fputs(" W", out);
        }
        if ((rule->flags & GEN_RULE_FLAG_COMMUTES) != 0u) {
            fputs(" C", out);
        }
        if ((rule->flags & GEN_RULE_SIGNED) != 0u) {
            fputs(" S", out);
        }
        if ((rule->flags & GEN_RULE_UNSIGNED) != 0u) {
            fputs(" U", out);
        }
        fprintf(out, " | %u |", rule->result_width);
        if (rule->result_resource != 0u) {
            fprintf(out, " %s",
                    desc.resources[rule->result_resource - 1u].name);
        }
        fprintf(out, " | %u |", rule->cost);
        for (j = 0; j < (int)rule->recipe_len; ++j) {
            const GenStep *step = &rule->recipe[j];

            if (j > 0) {
                fputs("; ", out);
            }
            fprintf(out, "%s%s",
                    desc.opcodes[step->opcode - GEN_OP_FIRST].name,
                    step->condition != 0u
                        ? desc.conditions[step->condition].name
                        : "");
            for (k = 0; k < (int)step->operand_count; ++k) {
                const char *source;

                switch (step->sources[k]) {
                case 1: source = "A"; break;
                case 2: source = "B"; break;
                case 3: source = "R"; break;
                case 4: source = "R1"; break;
                case 5: source = "R2"; break;
                case 6: source = "R4"; break;
                case 7: source = "R8"; break;
                case 8: source = "IM"; break;
                case 9: source = "MA"; break;
                case 10: source = "MR"; break;
                case 11: source = "F"; break;
                case 12: source = "L"; break;
                default: source = ""; break;
                }
                fprintf(out, "%s%s", k == 0 ? " " : ",", source);
                if (step->sources[k] == 11 &&
                    step->operand_resources[k] != 0u) {
                    fprintf(out, "(%s)",
                            desc.resources[step->operand_resources[k] - 1u]
                                .name);
                }
            }
        }
        fputs(" |\n", out);
    }

    fprintf(out,
            "\n## Allocation costs\n\n"
            "| Weight | Value |\n| --- | ---: |\n"
            "| move | %u |\n| spill | %u |\n| reload | %u |\n"
            "| call_clobber | %u |\n",
            desc.cost_move, desc.cost_spill, desc.cost_reload,
            desc.cost_call_clobber);

    fputs("\n## ABI profile\n\n"
          "Argument sequence positions are zero based.\n\n"
          "| Width | Position 0 | 1 | 2 | 3 | 4 | 5 | Return |\n"
          "| ---: | --- | --- | --- | --- | --- | --- | --- |\n", out);
    {
        static const long widths[4] = { 8, 4, 2, 1 };
        int w;

        for (w = 0; w < 4; ++w) {
            fprintf(out, "| %ld |", widths[w]);
            for (i = 0; i < 6; ++i) {
                fprintf(out, " %s |",
                        desc.resources[desc.argseq[w][i] - 1u].name);
            }
            fprintf(out, " %s |\n",
                    desc.resources[desc.retseq[w] - 1u].name);
        }
    }
    fprintf(out,
            "\nFrame base: %s. Stack pointer: %s. Spill slot size %u\n"
            "bytes, alignment %u bytes.\n",
            desc.resources[desc.frame_base - 1u].name,
            desc.resources[desc.stack_pointer - 1u].name,
            desc.spill_size, desc.spill_align);

    fprintf(out,
            "\n## Assembly syntax\n\n"
            "The M5 profile emits GNU assembler Intel syntax.\n\n"
            "- Intel syntax directive: `%s`\n"
            "- Text section: `%s`\n"
            "- Global label: `%s`\n"
            "- Local label: `%s`\n"
            "- Alignment: `%s`\n"
            "- Comment prefix: `%s`\n",
            desc.syntax_intel, desc.syntax_text, desc.syntax_globl,
            desc.syntax_local, desc.syntax_align, desc.syntax_comment);

    fclose(out);
}

/* --- main ---------------------------------------------------------- */

static const char *const DEF_FILES[7] = {
    "targets/x86_64/registers.def",
    "targets/x86_64/instructions.def",
    "targets/x86_64/effects.def",
    "targets/x86_64/constraints.def",
    "targets/x86_64/selector_rules.def",
    "targets/x86_64/allocation_costs.def",
    "targets/x86_64/abi_sysv.def",
};

int main(int argc, char **argv)
{
    const char *def_root = (argc > 1) ? argv[1] : ".";
    const char *out_root = (argc > 2) ? argv[2] : def_root;
    char path[512];
    char *buffers[7];
    size_t lengths[7];
    uint32_t fingerprint = 2166136261u;
    uint32_t check_fingerprint = 2166136261u;
    char *text;
    size_t text_len;
    int i;

    /* Pass one: read and parse every .def file in fixed order. */
    for (i = 0; i < 7; ++i) {
        if (sl_len(def_root) + sl_len(DEF_FILES[i]) + 2u >=
            sizeof(path)) {
            die("path too long");
        }
        sprintf(path, "%s/%s", def_root, DEF_FILES[i]);
        text = read_file(path, &text_len);
        switch (i) {
        case 0: parse_registers(text); break;
        case 1: parse_instructions(text); break;
        case 2: parse_effects(text); break;
        case 3: parse_constraints(text); break;
        case 4: parse_rules(text); break;
        case 5: parse_costs(text); break;
        default: parse_abi(text); break;
        }
        free(text);
    }

    /* Validate against the frozen identity contract before emitting. */
    validate_description();

    /* Pass two: canonicalize every .def file and fingerprint the
     * concatenation. */
    for (i = 0; i < 7; ++i) {
        if (sl_len(def_root) + sl_len(DEF_FILES[i]) + 2u >=
            sizeof(path)) {
            die("path too long");
        }
        sprintf(path, "%s/%s", def_root, DEF_FILES[i]);
        buffers[i] = canonicalize_file(path, &lengths[i]);
        fingerprint = fnv1a_update(fingerprint, buffers[i], lengths[i]);
    }

    /* Pass three: independent re-read and re-hash. The two values
     * must agree; this catches nondeterministic canonicalization. */
    for (i = 0; i < 7; ++i) {
        if (sl_len(def_root) + sl_len(DEF_FILES[i]) + 2u >=
            sizeof(path)) {
            die("path too long");
        }
        sprintf(path, "%s/%s", def_root, DEF_FILES[i]);
        {
            char *again = canonicalize_file(path, &text_len);

            check_fingerprint =
                fnv1a_update(check_fingerprint, again, text_len);
            if (text_len != lengths[i] ||
                sl_mcmp(again, buffers[i], text_len) != 0) {
                die("canonicalization is not stable for %s",
                    DEF_FILES[i]);
            }
            free(again);
        }
    }
    if (check_fingerprint != fingerprint) {
        die("fingerprint recomputation disagrees");
    }
    if (fingerprint == 0u) {
        die("fingerprint is zero");
    }

    /* Emit the three artifacts. */
    emit_c(out_root, fingerprint);
    emit_lean(out_root, fingerprint);
    emit_md(out_root, fingerprint);

    for (i = 0; i < 7; ++i) {
        free(buffers[i]);
    }

    printf("gen_target_tables: fingerprint 0x%08x, %d resources, "
           "%d opcodes, %d rules\n",
           fingerprint, desc.resource_count, desc.opcode_count,
           desc.rule_count);
    return 0;
}
