/*
 * Parser integration tests (src/parser.h contract; design sections
 * 2.3, 3.6; plan.md milestone M4).
 *
 * Every test drives the parser exactly the way compiler.c wires the
 * wave 4 pipeline: create the singleton source manager, register and
 * map a temporary main file, create the preprocessor, then create
 * the type and symbol singletons and the parser, run the translation
 * unit, inspect the bound symbols and types, and destroy everything
 * in reverse order.
 *
 * Conformance basis: every accept/reject expectation in this file
 * was probed against GCC 14.2 with -std=c23 -pedantic-errors during
 * development of src/parser.c (wave 4 record). Unsupported forms
 * that GCC accepts (initializers, function definitions, constexpr,
 * variadic prototypes, non literal array bounds) are expected to be
 * REJECTED here with at least one error: the spaceyc0 profile
 * diagnoses recognized-but-unimplemented constructs (design 1.4).
 *
 * Fixed documented caps: 8 captured symbol records, 32 bound name
 * bytes, 96 path bytes, 160 diagnostic message bytes. No stdio, no
 * malloc family, no VLA, no recursion. Temp files live under
 * build/parser_test_*.c and are unlinked by every test.
 */

#include "parser.h"
#include "declarator.h"
#include "interner.h"
#include "preprocessor.h"
#include "source.h"
#include "symbol.h"
#include "token.h"
#include "type.h"
#include "scstd/base.h"
#include "scstd/diagnostic.h"
#include "scstd/file.h"
#include "test_harness.h"

#include <stddef.h>

/* ---- helpers ---------------------------------------------------------- */

static size_t pt_strlen(const char *s)
{
    size_t length = 0u;

    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String pt_str(const char *s)
{
    SC_String out;

    out.data = s;
    out.length = pt_strlen(s);
    return out;
}

/* Diagnostic capture: counts errors and copies the last message. */
#define PT_MAX_MESSAGE 160u
static uint32_t pt_diag_errors;
static char pt_last_message[PT_MAX_MESSAGE];
static size_t pt_last_message_len;

static void pt_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                    SC_String message, void *user)
{
    size_t i;
    size_t bounded;

    (void)location;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        pt_diag_errors++;
        bounded = message.length;
        if (bounded > PT_MAX_MESSAGE - 1u) {
            bounded = PT_MAX_MESSAGE - 1u;
        }
        for (i = 0u; i < bounded; ++i) {
            pt_last_message[i] = message.data[i];
        }
        pt_last_message_len = bounded;
        pt_last_message[bounded] = '\0';
    }
}

static bool pt_message_contains(const char *needle)
{
    size_t needle_len = pt_strlen(needle);
    size_t i;

    if (pt_last_message_len < needle_len) {
        return false;
    }
    for (i = 0u; i + needle_len <= pt_last_message_len; ++i) {
        size_t j;

        for (j = 0u; j < needle_len; ++j) {
            if (pt_last_message[i + j] != needle[j]) {
                break;
            }
        }
        if (j == needle_len) {
            return true;
        }
    }
    return false;
}

/* One run's captured result. */
typedef struct {
    uint32_t errors;         /* parser error count */
    uint32_t diag_errors;    /* sink-observed error diagnostics */
    uint32_t decls;
    uint32_t rejected;
    size_t symbols;          /* sc_symbol_count */
    size_t types;            /* sc_type_table_count */
    size_t scopes;           /* sc_symbol_scope_count */
    bool run_ok;             /* sc_parser_run returned SC_OK */
    bool resource;           /* sc_parser_run returned SC_OUT_OF_MEMORY */
} PtResult;

static PtResult g_pt;

/* Creates, registers, and maps the main file (file_test.c pattern). */
static bool pt_create_file(const char *path, const char *content)
{
    SC_File file;
    SC_String data = pt_str(content);
    size_t written = 0u;

    if (sc_file_open(&file, pt_str(path), false, true, true, true) !=
        SC_OK) {
        return false;
    }
    if (data.length > 0u &&
        (sc_file_write(&file, data.data, data.length, &written) !=
             SC_OK ||
         written != data.length)) {
        sc_file_close(&file);
        (void)sc_file_unlink(pt_str(path));
        return false;
    }
    sc_file_close(&file);
    return true;
}

/*
 * Runs one source through the full wave 4 pipeline and captures the
 * result. The diagnostics sink is reinstalled per run so the error
 * counters are exact.
 */
static bool pt_run(const char *content)
{
    const char *path = "build/parser_test_main.c";
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    uint32_t file_id;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Parser *parser;
    SC_Status status;

    g_pt = (PtResult){0};
    pt_diag_errors = 0u;
    pt_last_message_len = 0u;
    pt_last_message[0] = '\0';

    if (!pt_create_file(path, content)) {
        sc_test_fail(__FILE__, __LINE__, "cannot create the test file");
        return false;
    }
    (void)sc_diag_init(pt_sink, NULL);

    mgr = sc_source_create();
    if (mgr == NULL) {
        sc_test_fail(__FILE__, __LINE__, "source manager create failed");
        return false;
    }
    if (sc_source_register(mgr, pt_str(path), &file_id) != SC_OK ||
        sc_source_map(mgr, file_id, &mapping) != SC_OK) {
        sc_test_fail(__FILE__, __LINE__, "register or map failed");
        sc_source_destroy(mgr);
        return false;
    }

    input.file_id = file_id;
    input.path = pt_str(path);
    input.input = &mapping;
    pp = sc_pp_create(&input);
    types = (pp != NULL) ? sc_type_table_create() : NULL;
    symbols = (types != NULL) ? sc_symbol_table_create() : NULL;
    parser = (symbols != NULL) ? sc_parser_create(pp, types, symbols)
                               : NULL;
    if (parser == NULL) {
        sc_test_fail(__FILE__, __LINE__, "pipeline create failed");
        if (symbols != NULL) {
            sc_symbol_table_destroy(symbols);
        }
        if (types != NULL) {
            sc_type_table_destroy(types);
        }
        if (pp != NULL) {
            sc_pp_destroy(pp);
        }
        sc_source_destroy(mgr);
        return false;
    }

    status = sc_parser_run(parser);
    g_pt.errors = sc_parser_error_count(parser);
    g_pt.decls = sc_parser_decl_count(parser);
    g_pt.rejected = sc_parser_rejected_count(parser);
    g_pt.symbols = sc_symbol_count(symbols);
    g_pt.types = sc_type_table_count(types);
    g_pt.scopes = sc_symbol_scope_count(symbols);
    g_pt.run_ok = (status == SC_OK);
    g_pt.resource = (status == SC_OUT_OF_MEMORY);
    g_pt.diag_errors = pt_diag_errors;

    sc_parser_destroy(parser);
    sc_symbol_table_destroy(symbols);
    sc_type_table_destroy(types);
    sc_pp_destroy(pp);
    sc_source_destroy(mgr);
    (void)sc_file_unlink(pt_str(path));
    return true;
}

/* Looks a name up after a run: only usable inside a dedicated run
 * helper that keeps its tables live; the shared pt_run destroys
 * them. Dedicated helpers below spell their own pipeline when they
 * need table inspection. */

/* ---- positive declarations -------------------------------------------- */

static void positive_scalars(void)
{
    if (!pt_run("int x;\n"
                "unsigned long long ull;\n"
                "signed char sc;\n"
                "unsigned char uc;\n"
                "bool b;\n"
                "_Bool b2;\n"
                "float f;\n"
                "double d;\n"
                "short s;\n"
                "long l;\n"
                "unsigned u;\n"
                "signed sg;\n"
                "void *v;\n"
                "int const volatile cv;\n"
                "char * const p;\n"
                "const int ci;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.decls, 16u);
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 16u);
}

static void positive_storage(void)
{
    if (!pt_run("static int s;\n"
                "extern int e;\n"
                "int t;\n"
                "static int s2;\n"
                "int static s3;\n"
                "extern int t2;\n"
                "int t2;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    /* t2 is declared extern then tentatively: one binding. */
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 6u);
}

static void positive_declarators(void)
{
    if (!pt_run("int *p;\n"
                "int **pp;\n"
                "int a[7];\n"
                "int m[2][3];\n"
                "int a2[];\n"
                "int (*pa)[3];\n"
                "int *ap[3];\n"
                "int (*f)(void);\n"
                "int (*fs[4])(void);\n"
                "int g(int, double);\n"
                "int h(int (*cb)(void));\n"
                "int (*(*deep)(int))(char);\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 12u);
    /* Prototype scopes must be popped: only the file scope remains. */
    SC_TEST_ASSERT_EQ_U64(g_pt.scopes, 1u);
}

static void positive_typedefs(void)
{
    if (!pt_run("typedef int T;\n"
                "typedef int T;\n"
                "typedef T *TP;\n"
                "typedef int F(void);\n"
                "T t;\n"
                "TP tp;\n"
                "F *fp;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    /* T, TP, F, t, tp, fp: the identical typedef redeclaration
     * keeps one binding. */
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 6u);
}

static void positive_tags(void)
{
    if (!pt_run("struct s;\n"
                "struct s;\n"
                "struct s *sp;\n"
                "union u;\n"
                "union u *up;\n"
                "extern struct s sx;\n"
                "int f(struct s *p);\n"
                "int f(struct s *p);\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT(g_pt.symbols >= 6u); /* tags + objects + f */
}

static void positive_static_assert(void)
{
    if (!pt_run("static_assert(1);\n"
                "static_assert(1, \"ok\");\n"
                "static_assert('A');\n"
                "static_assert(0x10);\n"
                "static_assert(0b101);\n"
                "_Static_assert(1);\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.decls, 6u);
}

static void positive_redeclarations(void)
{
    if (!pt_run("int f(void);\n"
                "int f();\n"
                "int f(void);\n"
                "int x;\n"
                "int x;\n"
                "int a[];\n"
                "int a[3];\n"
                "static void sv(void);\n"
                "void sv(void);\n"
                "static int si;\n"
                "extern int si;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 5u);
}

static void positive_array_literal_bounds(void)
{
    if (!pt_run("int a[10];\n"
                "int b[0x10];\n"
                "int c[010];\n"
                "int d[0b101];\n"
                "int e[10u];\n"
                "int f[10UL];\n"
                "int g[10llu];\n"
                "int h[1'000];\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 8u);
}

static void positive_macro_to_parser(void)
{
    if (!pt_run("#define T int\n"
                "#define ZERO 0\n"
                "#if ZERO\n"
                "int dead;\n"
                "#endif\n"
                "T x;\n"
                "T *tp;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    /* x and tp bind; `dead` is inside the skipped group. */
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 2u);
}

static void positive_no_declarator(void)
{
    if (!pt_run("int;\n"
                "struct tag;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.decls, 2u);
    /* The tag binds in the tag namespace; the ordinary count is
     * still reported through sc_symbol_count (namespaces share the
     * record array). */
    SC_TEST_ASSERT(g_pt.symbols >= 1u);
}

/* ---- negative syntax and semantics ------------------------------------ */

static void negative_no_type_specifier(void)
{
    if (!pt_run("x;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(!g_pt.run_ok);
}

static void negative_duplicate_specifiers(void)
{
    if (!pt_run("unsigned unsigned u;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("int int i;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("short short s;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("bool _Bool b;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("long long long t;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

static void negative_bad_combinations(void)
{
    if (!pt_run("void char v;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("float int f;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("signed unsigned s;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("long double d;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("long double"));
}

static void negative_storage_rules(void)
{
    if (!pt_run("register int r;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("auto int a;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("static typedef int T;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("static static int x;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("inline int x;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

static void negative_redeclarations(void)
{
    if (!pt_run("int x;\n"
                "long x;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("conflicting types"));
    if (!pt_run("typedef int T;\n"
                "typedef long T;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("typedef int T;\n"
                "int T;\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("different kind"));
    if (!pt_run("extern int x;\n"
                "static int x;\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("static declaration follows"));
}

static void negative_prototypes(void)
{
    if (!pt_run("int f(void, int);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("void"));
    SC_TEST_ASSERT(!g_pt.run_ok);
    if (!pt_run("int f(int x, int x);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("redefinition of parameter"));
    if (!pt_run("int (*fp)(void);\n"
                "int (*fp)(int);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("conflicting types"));
}

static void negative_zero_and_bad_bounds(void)
{
    if (!pt_run("int a[0];\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("int a[1'000'000'000'000];\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

static void negative_incomplete_objects(void)
{
    if (!pt_run("struct s;\n"
                "struct s sv;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    /* extern with incomplete type is allowed (probed). */
    if (!pt_run("struct s;\n"
                "extern struct s sx;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
}

static void negative_enum_forward(void)
{
    if (!pt_run("enum e;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("enum"));
}

static void negative_static_assert(void)
{
    if (!pt_run("static_assert(0);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("static assertion failed"));
    if (!pt_run("static_assert(0, \"why\");\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("static assertion failed"));
    SC_TEST_ASSERT(pt_message_contains("why"));
    /*
     * M5: a full constant expression condition is accepted; the
     * one argument form without the message parses and the
     * assertion passes (gcc 14.2 -std=c23 -pedantic-errors
     * accepts `static_assert(1+1);`).
     */
    if (!pt_run("static_assert(1+1);\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors == 0u);
    SC_TEST_ASSERT(!pt_message_contains("M5"));
}

/* ---- unsupported constructs are diagnosed ------------------------------ */

static void unsupported_initializers(void)
{
    if (!pt_run("int x = 5;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("initializers"));
}

static void unsupported_function_definitions(void)
{
    if (!pt_run("void f(void) { }\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("M6"));
    /* The definition skip must not swallow following declarations. */
    if (!pt_run("void f(void) { }\n"
                "int after;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors == 1u);
    SC_TEST_ASSERT(g_pt.symbols >= 2u); /* f bound, after bound */
}

static void unsupported_variadic(void)
{
    if (!pt_run("int f(int, ...);\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("variadic"));
}

static void unsupported_modern_keywords(void)
{
    static const char *sources[] = {
        "constexpr int c = 1;\n",
        "thread_local int t;\n",
        "typeof(int) y;\n",
        "typeof_unqual(int) y;\n",
        "alignas(4) int x;\n",
        "_Alignas(4) int x;\n",
        "_BitInt(32) b;\n",
        "_Decimal32 d;\n",
        "_Complex double z;\n",
        "_Atomic int a;\n",
        "int * _Atomic ap;\n",
        "nullptr n;\n",
        "struct S { int m; };\n",
        "enum E { A };\n",
    };
    size_t i;

    for (i = 0u; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        if (!pt_run(sources[i])) {
            return;
        }
        SC_TEST_ASSERT(g_pt.errors >= 1u);
    }
}

static void unsupported_vla(void)
{
    /*
     * M5: constant expression bounds parse; a NON constant bound
     * (an object reference) stays rejected as not an integer
     * constant expression (probed: gcc rejects `int n; int a[n];`
     * with "size of array 'a' is not an integer constant
     * expression").
     */
    if (!pt_run("int a[3+4];\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors == 0u);
    if (!pt_run("int n;\n"
                "int a[n];\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains(
        "not an integer constant expression"));
}

/* ---- recovery ---------------------------------------------------------- */

static void recovery_reports_all_errors(void)
{
    if (!pt_run("unsigned unsigned a;\n"
                "int ok1;\n"
                "int x; long x;\n"
                "int ok2;\n"
                "static_assert(0);\n")) {
        return;
    }
    /* Three bad declarations, three errors; the good ones bind. */
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 3u);
    SC_TEST_ASSERT(g_pt.symbols >= 3u); /* ok1, ok2, x(first) */
}

static void recovery_stuck_tokens(void)
{
    if (!pt_run(";;;\n"
                "int ok;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(g_pt.symbols >= 1u);
}

static void counters_rejected_and_completed(void)
{
    if (!pt_run("int good;\n"
                "constexpr int bad = 1;\n"
                "int good2;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(g_pt.rejected >= 1u);
    SC_TEST_ASSERT(g_pt.decls >= 2u);
}

/* ---- symbol inspection: dedicated pipeline ------------------------------ */

/* Inspects the type shape of one declared object through a kept-alive
 * table, then destroys the pipeline. */
static bool pt_inspect(const char *source, const char *name,
                       uint16_t *kind_out, uint32_t *base_out,
                       uint16_t *quals_out)
{
    const char *path = "build/parser_test_inspect.c";
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    uint32_t file_id;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Parser *parser;
    SC_Interner *interner;
    SC_String spelling;
    uint32_t name_id;
    uint32_t index;
    const SC_Symbol *record;
    const SC_Type *type;
    bool ok = false;

    if (!pt_create_file(path, source)) {
        return false;
    }
    (void)sc_diag_init(pt_sink, NULL);
    pt_diag_errors = 0u;
    mgr = sc_source_create();
    if (mgr == NULL) {
        return false;
    }
    if (sc_source_register(mgr, pt_str(path), &file_id) != SC_OK ||
        sc_source_map(mgr, file_id, &mapping) != SC_OK) {
        sc_source_destroy(mgr);
        return false;
    }
    input.file_id = file_id;
    input.path = pt_str(path);
    input.input = &mapping;
    pp = sc_pp_create(&input);
    types = sc_type_table_create();
    symbols = sc_symbol_table_create();
    parser = sc_parser_create(pp, types, symbols);
    if (parser == NULL) {
        goto done;
    }
    (void)sc_parser_run(parser);
    interner = sc_pp_interner(pp);
    if (interner == NULL) {
        goto done;
    }
    spelling = pt_str(name);
    name_id = sc_interner_lookup(interner, spelling);
    if (name_id == 0u) {
        goto done;
    }
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    if (index == SC_SYMBOL_INDEX_NONE) {
        goto done;
    }
    record = sc_symbol_get(symbols, index);
    type = sc_type_get(types, record->type_id);
    if (type == NULL) {
        goto done;
    }
    *kind_out = type->kind;
    *base_out = type->base_type;
    *quals_out = type->qualifiers;
    ok = true;

done:
    if (parser != NULL) {
        sc_parser_destroy(parser);
    }
    if (symbols != NULL) {
        sc_symbol_table_destroy(symbols);
    }
    if (types != NULL) {
        sc_type_table_destroy(types);
    }
    if (pp != NULL) {
        sc_pp_destroy(pp);
    }
    sc_source_destroy(mgr);
    (void)sc_file_unlink(pt_str(path));
    return ok;
}

static void inspect_pointer_chain(void)
{
    uint16_t kind = 0u;
    uint32_t base = 0u;
    uint16_t quals = 0u;

    /* int *p: pointer to int. */
    SC_TEST_ASSERT(pt_inspect("int *p;\n", "p", &kind, &base, &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(base, SC_TYPE_ID_INT);
    /* int * const cp: the const qualifies the pointer itself. */
    SC_TEST_ASSERT(pt_inspect("int * const cp;\n", "cp", &kind, &base,
                              &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_POINTER);
    SC_TEST_ASSERT_EQ_U64(quals, SC_TYPE_QUAL_CONST);
    /* const int ci: qualified base. */
    SC_TEST_ASSERT(pt_inspect("const int ci;\n", "ci", &kind, &base,
                              &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_INTEGER);
    SC_TEST_ASSERT_EQ_U64(quals, SC_TYPE_QUAL_CONST);
}

static void inspect_array_shapes(void)
{
    uint16_t kind = 0u;
    uint32_t base = 0u;
    uint16_t quals = 0u;

    SC_TEST_ASSERT(pt_inspect("int a[3];\n", "a", &kind, &base, &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_ARRAY);
    SC_TEST_ASSERT_EQ_U64(base, SC_TYPE_ID_INT);
    /* int m[2][3]: array 2 of array 3 of int. */
    SC_TEST_ASSERT(pt_inspect("int m[2][3];\n", "m", &kind, &base,
                              &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_ARRAY);
    /* The element is itself an array. */
    {
        const char *path = "build/parser_test_inspect.c";
        SC_SourceManager *mgr;
        SC_Bytes mapping;
        uint32_t file_id;
        SC_PreprocessorInput input;
        SC_Preprocessor *pp;
        SC_TypeTable *types;
        SC_SymbolTable *symbols;
        SC_Parser *parser;
        SC_Interner *interner;
        uint32_t name_id;
        uint32_t index;
        const SC_Symbol *record;
        const SC_Type *outer;
        const SC_Type *inner;

        (void)quals;
        if (!pt_create_file(path, "int m[2][3];\n")) {
            return;
        }
        (void)sc_diag_init(pt_sink, NULL);
        mgr = sc_source_create();
        SC_TEST_ASSERT(mgr != NULL);
        if (sc_source_register(mgr, pt_str(path), &file_id) != SC_OK ||
            sc_source_map(mgr, file_id, &mapping) != SC_OK) {
            sc_source_destroy(mgr);
            return;
        }
        input.file_id = file_id;
        input.path = pt_str(path);
        input.input = &mapping;
        pp = sc_pp_create(&input);
        types = sc_type_table_create();
        symbols = sc_symbol_table_create();
        parser = sc_parser_create(pp, types, symbols);
        SC_TEST_ASSERT(parser != NULL);
        (void)sc_parser_run(parser);
        interner = sc_pp_interner(pp);
        SC_TEST_ASSERT(interner != NULL);
        name_id = sc_interner_lookup(interner, pt_str("m"));
        index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
        record = sc_symbol_get(symbols, index);
        outer = sc_type_get(types, record->type_id);
        SC_TEST_ASSERT_EQ_U64(outer->kind, SC_TYPE_ARRAY);
        SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types,
                                                     record->type_id),
                              2u);
        inner = sc_type_get(types, outer->base_type);
        SC_TEST_ASSERT_EQ_U64(inner->kind, SC_TYPE_ARRAY);
        SC_TEST_ASSERT_EQ_U64(sc_type_array_elements(types,
                                                     outer->base_type),
                              3u);
        sc_parser_destroy(parser);
        sc_symbol_table_destroy(symbols);
        sc_type_table_destroy(types);
        sc_pp_destroy(pp);
        sc_source_destroy(mgr);
        (void)sc_file_unlink(pt_str(path));
    }
}

static void inspect_function_shapes(void)
{
    uint16_t kind = 0u;
    uint32_t base = 0u;
    uint16_t quals = 0u;

    /* int f(void): function returning int; the lone void parameter
     * normalized to a zero parameter prototype. */
    SC_TEST_ASSERT(pt_inspect("int f(void);\n", "f", &kind, &base,
                              &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_FUNCTION);
    SC_TEST_ASSERT_EQ_U64(base, SC_TYPE_ID_INT);
    /* int f(); is the same prototype as int f(void) (C23). */
    SC_TEST_ASSERT(pt_inspect("int g();\n", "g", &kind, &base, &quals));
    SC_TEST_ASSERT_EQ_U64(kind, SC_TYPE_FUNCTION);
}

static void inspect_kind_flags(void)
{
    /* static object: internal linkage + static storage + tentative. */
    const char *path = "build/parser_test_inspect.c";
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    uint32_t file_id;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Parser *parser;
    SC_Interner *interner;
    uint32_t name_id;
    uint32_t index;
    const SC_Symbol *record;

    if (!pt_create_file(path,
                        "static int si;\n"
                        "extern int ei;\n"
                        "int ti;\n"
                        "static void sf(void);\n"
                        "void ef(void);\n"
                        "typedef int TT;\n")) {
        return;
    }
    (void)sc_diag_init(pt_sink, NULL);
    mgr = sc_source_create();
    SC_TEST_ASSERT(mgr != NULL);
    if (sc_source_register(mgr, pt_str(path), &file_id) != SC_OK ||
        sc_source_map(mgr, file_id, &mapping) != SC_OK) {
        sc_source_destroy(mgr);
        return;
    }
    input.file_id = file_id;
    input.path = pt_str(path);
    input.input = &mapping;
    pp = sc_pp_create(&input);
    types = sc_type_table_create();
    symbols = sc_symbol_table_create();
    parser = sc_parser_create(pp, types, symbols);
    SC_TEST_ASSERT(parser != NULL);
    SC_TEST_ASSERT(sc_parser_run(parser) == SC_OK);
    interner = sc_pp_interner(pp);
    SC_TEST_ASSERT(interner != NULL);

    name_id = sc_interner_lookup(interner, pt_str("si"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_SYMBOL_OBJECT);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_INTERNAL_LINKAGE) != 0u);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_STATIC_STORAGE) != 0u);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_TENTATIVE) != 0u);

    name_id = sc_interner_lookup(interner, pt_str("ei"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_EXTERNAL_LINKAGE) != 0u);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_TENTATIVE) == 0u);

    name_id = sc_interner_lookup(interner, pt_str("ti"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_EXTERNAL_LINKAGE) != 0u);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_TENTATIVE) != 0u);

    name_id = sc_interner_lookup(interner, pt_str("sf"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_SYMBOL_FUNCTION);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_INTERNAL_LINKAGE) != 0u);

    name_id = sc_interner_lookup(interner, pt_str("ef"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_SYMBOL_FUNCTION);
    SC_TEST_ASSERT((record->flags & SC_SYMBOL_FLAG_EXTERNAL_LINKAGE) != 0u);

    name_id = sc_interner_lookup(interner, pt_str("TT"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_SYMBOL_TYPEDEF);

    sc_parser_destroy(parser);
    sc_symbol_table_destroy(symbols);
    sc_type_table_destroy(types);
    sc_pp_destroy(pp);
    sc_source_destroy(mgr);
    (void)sc_file_unlink(pt_str(path));
}

static void typedef_shadow_in_prototype(void)
{
    /* A parameter named T shadows the file typedef only inside the
     * prototype scope; the typedef binding survives. */
    const char *path = "build/parser_test_inspect.c";
    SC_SourceManager *mgr;
    SC_Bytes mapping;
    uint32_t file_id;
    SC_PreprocessorInput input;
    SC_Preprocessor *pp;
    SC_TypeTable *types;
    SC_SymbolTable *symbols;
    SC_Parser *parser;
    SC_Interner *interner;
    uint32_t name_id;
    uint32_t index;
    const SC_Symbol *record;

    if (!pt_create_file(path, "typedef int T;\nint f(int T);\n")) {
        return;
    }
    (void)sc_diag_init(pt_sink, NULL);
    mgr = sc_source_create();
    SC_TEST_ASSERT(mgr != NULL);
    if (sc_source_register(mgr, pt_str(path), &file_id) != SC_OK ||
        sc_source_map(mgr, file_id, &mapping) != SC_OK) {
        sc_source_destroy(mgr);
        return;
    }
    input.file_id = file_id;
    input.path = pt_str(path);
    input.input = &mapping;
    pp = sc_pp_create(&input);
    types = sc_type_table_create();
    symbols = sc_symbol_table_create();
    parser = sc_parser_create(pp, types, symbols);
    SC_TEST_ASSERT(parser != NULL);
    SC_TEST_ASSERT(sc_parser_run(parser) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_symbol_scope_count(symbols), 1u);
    interner = sc_pp_interner(pp);
    SC_TEST_ASSERT(interner != NULL);
    name_id = sc_interner_lookup(interner, pt_str("T"));
    index = sc_symbol_lookup(symbols, SC_NS_ORDINARY, name_id);
    record = sc_symbol_get(symbols, index);
    SC_TEST_ASSERT_EQ_U64(record->kind, SC_SYMBOL_TYPEDEF);
    sc_parser_destroy(parser);
    sc_symbol_table_destroy(symbols);
    sc_type_table_destroy(types);
    sc_pp_destroy(pp);
    sc_source_destroy(mgr);
    (void)sc_file_unlink(pt_str(path));
}

static void deep_nesting_no_recursion(void)
{
    /* 64 nested grouping parens around one pointer: the explicit
     * frame stack must handle arbitrary nesting (design 3.6). */
    static char source[600];
    size_t i = 0u;
    size_t k;

    source[i++] = 'i';
    source[i++] = 'n';
    source[i++] = 't';
    source[i++] = ' ';
    for (k = 0u; k < 64u; ++k) {
        source[i++] = '(';
    }
    source[i++] = '*';
    source[i++] = 'p';
    for (k = 0u; k < 64u; ++k) {
        source[i++] = ')';
    }
    source[i++] = ';';
    source[i] = '\0';
    if (!pt_run(source)) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    SC_TEST_ASSERT_EQ_U64(g_pt.symbols, 1u);
}

static void unterminated_declarator_eof(void)
{
    if (!pt_run("int (*p;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("int (*p\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

static void qualified_function_type_rejected(void)
{
    if (!pt_run("typedef int F(void);\n"
                "const F *fp;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("qualified function"));
}

static void restrict_rules(void)
{
    if (!pt_run("int * restrict rp;\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    if (!pt_run("restrict int r;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

static void string_message_static_assert(void)
{
    if (!pt_run("static_assert(1, \"message with spaces\");\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
}

static void null_contracts(void)
{
    SC_TEST_ASSERT(sc_parser_create(NULL, NULL, NULL) == NULL);
}

/* ---- table -------------------------------------------------------------- */
/* ---- review board W4-R1 constraint regressions ---------------------- */

/* GCC 14.2 probe: `signed float` and `unsigned double` are rejected
 * ("both 'signed' and 'float' in declaration specifiers"). The
 * collector previously admitted one sign specifier on the floating
 * types and silently typed the declaration. */
static void review_signed_float_rejected(void)
{
    if (!pt_run("signed float f1;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    if (!pt_run("unsigned double d;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
}

/* GCC probe: `int f(const void);` is rejected ("'void' as only
 * parameter may not be qualified"); the unqualified lone void stays
 * the zero-parameter prototype. */
static void review_qualified_lone_void_rejected(void)
{
    if (!pt_run("int f(const void);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("only parameter"));
    SC_TEST_ASSERT(!g_pt.run_ok);
}

/* GCC probes: parameters accept `register` and reject every other
 * storage class ("storage class specified for parameter"); the
 * shared file-scope rules previously produced a nonsense message
 * here. A named void parameter is ACCEPTED by GCC in declarations
 * (probed) and stays accepted. */
static void review_parameter_storage_rules(void)
{
    if (!pt_run("int f(register int x);\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
    if (!pt_run("int f(auto int x);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("storage class specified for"
                                       " parameter"));
    if (!pt_run("int f(static int y);\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("storage class specified for"
                                       " parameter"));
    if (!pt_run("int f(void z);\n")) {
        return;
    }
    SC_TEST_ASSERT_EQ_U64(g_pt.errors, 0u);
}

/* Review board W4-R1 F7: `int a[3+4];` previously diagnosed the M5
 * deferral AND still bound `a` as int[3] (the partial literal);
 * the declaration must now bind nothing. */
static void review_bound_expression_binds_nothing(void)
{
    /*
     * M5 flipped this review case: the bound expression now binds
     * a as int[7], so the redeclaration `int a[3]` is a genuine
     * conflicting types error (the M4 era left a unbound and the
     * conflict never fired). The conflict diagnostic IS the M5
     * expectation.
     */
    if (!pt_run("int a[3+4];\n"
                "int a[3];\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("conflicting types"));
}

/* Review board W4-R1 F15: `[[deprecated]] int x;` is diagnosed with
 * the attribute message (a real peek decides), not a generic one. */
static void review_attribute_message(void)
{
    if (!pt_run("[[deprecated]] int x;\n")) {
        return;
    }
    SC_TEST_ASSERT(pt_message_contains("attribute specifiers"));
}

/* Review board W4-R1 F1: composed diagnostics must be NUL
 * terminated; the second declaration's composed message must not
 * carry trailing garbage (previously an over-read of stale arena
 * bytes). Assert the exact spelling. */
static void review_composed_message_terminated(void)
{
    /* A KIND clash (typedef name vs object) exercises the composed
     * diagnostic; `int x; void x;` is a type clash and carries a
     * different message. */
    if (!pt_run("typedef int T;\n"
                "int T;\n")) {
        return;
    }
    SC_TEST_ASSERT(g_pt.errors >= 1u);
    SC_TEST_ASSERT(pt_message_contains("redeclared as different kind"
                                       " of symbol: 'T'"));
}



const SC_Test sc_parser_test_table[] = {
    {"parser/review.signed_float", review_signed_float_rejected},
    {"parser/review.qualified_lone_void", review_qualified_lone_void_rejected},
    {"parser/review.parameter_storage", review_parameter_storage_rules},
    {"parser/review.bound_expression", review_bound_expression_binds_nothing},
    {"parser/review.attribute_message", review_attribute_message},
    {"parser/review.composed_message", review_composed_message_terminated},
    {"parser.positive.scalars", positive_scalars},
    {"parser.positive.storage", positive_storage},
    {"parser.positive.declarators", positive_declarators},
    {"parser.positive.typedefs", positive_typedefs},
    {"parser.positive.tags", positive_tags},
    {"parser.positive.static_assert", positive_static_assert},
    {"parser.positive.redeclarations", positive_redeclarations},
    {"parser.positive.array_literal_bounds", positive_array_literal_bounds},
    {"parser.positive.macro_to_parser", positive_macro_to_parser},
    {"parser.positive.no_declarator", positive_no_declarator},
    {"parser.negative.no_type_specifier", negative_no_type_specifier},
    {"parser.negative.duplicate_specifiers", negative_duplicate_specifiers},
    {"parser.negative.bad_combinations", negative_bad_combinations},
    {"parser.negative.storage_rules", negative_storage_rules},
    {"parser.negative.redeclarations", negative_redeclarations},
    {"parser.negative.prototypes", negative_prototypes},
    {"parser.negative.zero_and_bad_bounds", negative_zero_and_bad_bounds},
    {"parser.negative.incomplete_objects", negative_incomplete_objects},
    {"parser.negative.enum_forward", negative_enum_forward},
    {"parser.negative.static_assert", negative_static_assert},
    {"parser.unsupported.initializers", unsupported_initializers},
    {"parser.unsupported.function_definitions",
     unsupported_function_definitions},
    {"parser.unsupported.variadic", unsupported_variadic},
    {"parser.unsupported.modern_keywords", unsupported_modern_keywords},
    {"parser.unsupported.vla", unsupported_vla},
    {"parser.recovery.all_errors", recovery_reports_all_errors},
    {"parser.recovery.stuck_tokens", recovery_stuck_tokens},
    {"parser.counters", counters_rejected_and_completed},
    {"parser.inspect.pointer_chain", inspect_pointer_chain},
    {"parser.inspect.array_shapes", inspect_array_shapes},
    {"parser.inspect.function_shapes", inspect_function_shapes},
    {"parser.inspect.kind_flags", inspect_kind_flags},
    {"parser.typedef.shadow_prototype", typedef_shadow_in_prototype},
    {"parser.nesting.deep_parens", deep_nesting_no_recursion},
    {"parser.nesting.unterminated", unterminated_declarator_eof},
    {"parser.qualifiers.function_type", qualified_function_type_rejected},
    {"parser.qualifiers.restrict", restrict_rules},
    {"parser.static_assert.string_message", string_message_static_assert},
    {"parser.contract.null_create", null_contracts},
};

const size_t sc_parser_test_table_count =
    sizeof(sc_parser_test_table) / sizeof(sc_parser_test_table[0]);
