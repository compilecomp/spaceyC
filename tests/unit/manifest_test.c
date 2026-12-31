/*
 * tests/unit/manifest_test.c — self tests for the corpus layer:
 * testing/corpus/manifest.c, import.c, and tags.c.
 *
 * Style follows tests/scstd/arena_test.c: static void case functions
 * using SC_TEST_ASSERT / SC_TEST_ASSERT_EQ_U64, an exported
 * SC_Test table (sc_manifest_test_table, wired into the registry by
 * tests/scstd/registry.c), and one small SC_Arena per test
 * (sc_arena_init / sc_arena_destroy) so every case owns its strings.
 *
 * Fixtures are real files under build/ct_manifest_fixtures/, written
 * through platform_write_file (the manifest parser reads through
 * platform_read_file, so the tests exercise the true I/O path). Each
 * test owns one fixture subdirectory, clears it at entry, and the
 * final case removes the whole fixture root with platform_remove_tree.
 *
 * No stdio, no heap. The frozen contracts being verified:
 *   - the manifest grammar (manifest.h): full key set, comments,
 *     trimming, defaults, and every ManifestStatus value reachable;
 *   - source paths resolve against the manifest's directory;
 *   - discovery walks recursively, filters *.ctest, collects one
 *     error message per malformed manifest, and sorts by id;
 *   - import.properties round trip (raw arena-copied contents);
 *   - the tags helper battery.
 */

#include "test_harness.h"
#include "scstd/arena.h"
#include "testing/include/manifest.h"
#include "testing/include/platform.h"
#include "testing/include/test_types.h"

#include <stddef.h>
#include <stdint.h>

/* Tag helpers (testing/corpus/tags.c; declared locally because the
 * frozen headers own the public surface). */
bool ct_tags_contains(const char *tags, const char *tag);
size_t ct_tags_count(const char *tags);

static const char manifest_fixture_root[] =
    "build/ct_manifest_fixtures";

/* ------------------------------------------------------------------ */
/* Fixture helpers                                                     */
/* ------------------------------------------------------------------ */

static size_t mt_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool mt_cstr_equal(const char *a, const char *b)
{
    size_t i = 0u;

    while (a[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static bool mt_join(char *dst, size_t capacity, const char *dir,
                    const char *name)
{
    size_t needed = platform_path_join(dir, name, dst, capacity);

    return needed != (size_t)-1 && needed <= capacity;
}

/* Clears one fixture subdirectory (leftovers from a failed previous
 * run must never change a test's outcome). */
static void mt_reset_dir(const char *sub)
{
    char dir_buf[1024];

    if (sub == NULL) {
        (void)platform_remove_tree(manifest_fixture_root);
        return;
    }
    if (mt_join(dir_buf, sizeof(dir_buf), manifest_fixture_root, sub)) {
        (void)platform_remove_tree(dir_buf);
    }
}

/* Writes text into <root>/<sub>/<name>, creating the directory. */
static bool mt_write(const char *sub, const char *name, const char *text)
{
    char dir_buf[1024];
    char path_buf[1024];

    if (!mt_join(dir_buf, sizeof(dir_buf), manifest_fixture_root, sub) ||
        !platform_mkdir_recursive(dir_buf) ||
        !mt_join(path_buf, sizeof(path_buf), dir_buf, name)) {
        return false;
    }
    return platform_write_file(path_buf, text, mt_cstr_len(text));
}

/* manifest_load over a fixture file. */
static ManifestStatus mt_load(const char *sub, const char *name,
                              TestManifest *manifest,
                              const char **message, SC_Arena *arena)
{
    char dir_buf[1024];
    char path_buf[1024];

    if (!mt_join(dir_buf, sizeof(dir_buf), manifest_fixture_root, sub) ||
        !mt_join(path_buf, sizeof(path_buf), dir_buf, name)) {
        return MANIFEST_E_IO;
    }
    return manifest_load(path_buf, manifest, message, (void *)arena);
}

/* ------------------------------------------------------------------ */
/* Parsing                                                             */
/* ------------------------------------------------------------------ */

/* The full fourteen-key grammar parses and every field lands. */
static void manifest_full_key_set_parses(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;
    char expected_source[1024];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("full");

    SC_TEST_ASSERT(mt_write("full", "basic.ctest",
        "# full key set\n"
        "id = c23.preproc.define.object\n"
        "standard = c23\n"
        "category = preprocessing\n"
        "kind = compile_run\n"
        "source = basic.c\n"
        "expected_compile = success\n"
        "expected_exit = 0\n"
        "optimization = O0,O2,O3\n"
        "differential = true\n"
        "requires_runtime = false\n"
        "timeout_ms = 10000\n"
        "xfail = false\n"
        "xfail_reason = owner: reason text\n"
        "tags = pp,macro\n"));

    st = mt_load("full", "basic.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(message == NULL);
    SC_TEST_ASSERT(mt_cstr_equal(m.id, "c23.preproc.define.object"));
    SC_TEST_ASSERT(mt_cstr_equal(m.category, "preprocessing"));
    SC_TEST_ASSERT(mt_cstr_equal(m.standard, "c23"));
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.kind,
                          (uint64_t)TEST_COMPILE_RUN);
    SC_TEST_ASSERT_EQ_U64(m.optimization_count, 3u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.optimization_levels[0],
                          (uint64_t)OPT_O0);
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.optimization_levels[1],
                          (uint64_t)OPT_O2);
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.optimization_levels[2],
                          (uint64_t)OPT_O3);
    SC_TEST_ASSERT(m.has_expected_compile);
    SC_TEST_ASSERT(m.expected_compile_success);
    SC_TEST_ASSERT(m.has_expected_exit);
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.expected_program_exit, 0u);
    SC_TEST_ASSERT_EQ_U64(m.timeout_ms, 10000u);
    SC_TEST_ASSERT(m.differential);
    SC_TEST_ASSERT(!m.requires_runtime);
    SC_TEST_ASSERT(!m.xfail);
    SC_TEST_ASSERT(mt_cstr_equal(m.xfail_reason, "owner: reason text"));
    SC_TEST_ASSERT(mt_cstr_equal(m.tags, "pp,macro"));

    SC_TEST_ASSERT(mt_join(expected_source, sizeof(expected_source),
                           "build/ct_manifest_fixtures/full",
                           "basic.c"));
    SC_TEST_ASSERT(mt_cstr_equal(m.source_path, expected_source));

    sc_arena_destroy(&a);
}

/* Minimal manifest: documented defaults, no surprises. */
static void manifest_defaults_apply(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("defaults");

    SC_TEST_ASSERT(mt_write("defaults", "min.ctest",
                            "id = a\nsource = b.c\n"));
    st = mt_load("defaults", "min.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(mt_cstr_equal(m.id, "a"));
    SC_TEST_ASSERT(mt_cstr_equal(m.standard, "c23"));
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.kind,
                          (uint64_t)TEST_COMPILE_PASS);
    SC_TEST_ASSERT_EQ_U64(m.timeout_ms, 10000u);
    SC_TEST_ASSERT_EQ_U64(m.optimization_count, 0u);
    SC_TEST_ASSERT(!m.differential);
    SC_TEST_ASSERT(!m.requires_runtime);
    SC_TEST_ASSERT(!m.xfail);
    SC_TEST_ASSERT(!m.has_expected_compile);
    SC_TEST_ASSERT(!m.has_expected_exit);
    SC_TEST_ASSERT(m.category == NULL);
    SC_TEST_ASSERT(m.tags == NULL);
    SC_TEST_ASSERT(m.xfail_reason == NULL);

    sc_arena_destroy(&a);
}

/* Comments, blank lines, CRLF endings, and trailing comments. */
static void manifest_comments_and_crlf_parse(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("comments");

    SC_TEST_ASSERT(mt_write("comments", "c.ctest",
        "# leading comment\r\n"
        "\r\n"
        "   \t\r\n"
        "   id = spaced.id   # trailing comment\r\n"
        "source = spaced.c\r\n"
        "kind = compile_pass\r\n"
        "tags = a , b\r\n"
        "# tail comment without newline"));
    st = mt_load("comments", "c.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(mt_cstr_equal(m.id, "spaced.id"));
    SC_TEST_ASSERT_EQ_U64((uint64_t)m.kind,
                          (uint64_t)TEST_COMPILE_PASS);
    SC_TEST_ASSERT(mt_cstr_equal(m.tags, "a , b"));

    sc_arena_destroy(&a);
}

/* ------------------------------------------------------------------ */
/* Every ManifestStatus value reachable                                */
/* ------------------------------------------------------------------ */

static void manifest_status_bad_line(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "bad_line.ctest",
                            "id = x\nthis line has no equals sign\n"));
    st = mt_load("status", "bad_line.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_SYNTAX);
    SC_TEST_ASSERT(message != NULL);
    /* A failed parse leaves a zeroed manifest. */
    SC_TEST_ASSERT(m.id == NULL);
    SC_TEST_ASSERT(m.source_path == NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_duplicate_key(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "dup.ctest",
                            "id = x\nsource = a.c\nid = y\n"));
    st = mt_load("status", "dup.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_SYNTAX);
    SC_TEST_ASSERT(message != NULL);
    SC_TEST_ASSERT(m.id == NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_unknown_key(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "unknown.ctest",
                            "id = x\nsource = a.c\nfrobnicate = 1\n"));
    st = mt_load("status", "unknown.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_SYNTAX);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_missing_id(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "no_id.ctest",
                            "source = a.c\nkind = compile_pass\n"));
    st = mt_load("status", "no_id.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_MISSING);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_missing_source(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "no_source.ctest", "id = x\n"));
    st = mt_load("status", "no_source.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_MISSING);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_xfail_without_reason(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "xfail.ctest",
                            "id = x\nsource = a.c\nxfail = true\n"));
    st = mt_load("status", "xfail.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_CONFLICT);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

static void manifest_status_bad_kind(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    SC_TEST_ASSERT(mt_write("status", "bad_kind.ctest",
                            "id = x\nsource = a.c\nkind = banana\n"));
    st = mt_load("status", "bad_kind.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_SYNTAX);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

/* Unreadable file: MANIFEST_E_IO (the last reachable status). */
static void manifest_status_io_error(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("status");

    st = mt_load("status", "does_not_exist.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_E_IO);
    SC_TEST_ASSERT(message != NULL);

    sc_arena_destroy(&a);
}

/* Status names are stable, distinct, and never NULL. */
static void manifest_status_names(void)
{
    const char *names[5];
    size_t i;
    size_t j;

    names[0] = manifest_status_name(MANIFEST_OK);
    names[1] = manifest_status_name(MANIFEST_E_IO);
    names[2] = manifest_status_name(MANIFEST_E_SYNTAX);
    names[3] = manifest_status_name(MANIFEST_E_MISSING);
    names[4] = manifest_status_name(MANIFEST_E_CONFLICT);
    for (i = 0u; i < 5u; ++i) {
        SC_TEST_ASSERT(names[i] != NULL);
        SC_TEST_ASSERT(names[i][0] != '\0');
        for (j = i + 1u; j < 5u; ++j) {
            SC_TEST_ASSERT(!mt_cstr_equal(names[i], names[j]));
        }
    }
}

/* ------------------------------------------------------------------ */
/* Source path resolution                                              */
/* ------------------------------------------------------------------ */

static void manifest_source_resolves_against_directory(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;
    char expected[1024];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("resolve");

    SC_TEST_ASSERT(mt_write("resolve/sub", "basic.ctest",
                            "id = x\nsource = basic.c\n"));
    st = mt_load("resolve/sub", "basic.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(mt_join(expected, sizeof(expected),
                           "build/ct_manifest_fixtures/resolve/sub",
                           "basic.c"));
    SC_TEST_ASSERT(mt_cstr_equal(m.source_path, expected));

    sc_arena_destroy(&a);
}

/* Absolute source paths are used verbatim. */
static void manifest_absolute_source_path(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("resolve");

    SC_TEST_ASSERT(mt_write("resolve", "abs.ctest",
                            "id = x\nsource = /an/absolute/path.c\n"));
    st = mt_load("resolve", "abs.ctest", &m, &message, &a);
    SC_TEST_ASSERT_EQ_U64((uint64_t)st, (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(mt_cstr_equal(m.source_path, "/an/absolute/path.c"));

    sc_arena_destroy(&a);
}

/* manifest_destroy clears the pointers (arena rewind is the normal
 * release path; the struct must not dangle). */
static void manifest_destroy_clears(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("destroy");

    SC_TEST_ASSERT(mt_write("destroy", "d.ctest",
                            "id = x\nsource = d.c\ntags = t\n"));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)mt_load("destroy", "d.ctest", &m, &message, &a),
        (uint64_t)MANIFEST_OK);
    SC_TEST_ASSERT(m.id != NULL);
    manifest_destroy(&m);
    SC_TEST_ASSERT(m.id == NULL);
    SC_TEST_ASSERT(m.source_path == NULL);
    SC_TEST_ASSERT(m.category == NULL);
    SC_TEST_ASSERT(m.standard == NULL);
    SC_TEST_ASSERT(m.xfail_reason == NULL);
    SC_TEST_ASSERT(m.tags == NULL);
    manifest_destroy(NULL); /* NULL is a tolerated no-op */

    sc_arena_destroy(&a);
}

/* ------------------------------------------------------------------ */
/* Discovery                                                           */
/* ------------------------------------------------------------------ */

/* Three good manifests in three subdirectories plus two malformed
 * ones: discovery returns 3 sorted manifests and 2 messages. */
static void manifest_discover_three_good_two_bad(void)
{
    SC_Arena a;
    TestManifest *manifests = NULL;
    size_t count = 0u;
    DiscoveryErrors bad;
    bool ok;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("discover");
    bad.messages = NULL;
    bad.count = 0u;

    SC_TEST_ASSERT(mt_write("discover/t1", "a.ctest",
                            "id = z.alpha\nsource = a.c\n"));
    SC_TEST_ASSERT(mt_write("discover/t1", "b.ctest",
                            "id = broken\nsource = b.c\nbogus = 1\n"));
    SC_TEST_ASSERT(mt_write("discover/t2", "c.ctest",
                            "id = m.beta\nsource = c.c\n"));
    SC_TEST_ASSERT(mt_write("discover/t2", "d.ctest",
                            "this is not a manifest\n"));
    SC_TEST_ASSERT(mt_write("discover/t3/deep", "e.ctest",
                            "id = a.gamma\nsource = e.c\n"));
    /* A non-.ctest file must be ignored. */
    SC_TEST_ASSERT(mt_write("discover/t1", "notes.txt", "hello\n"));

    ok = manifest_discover("build/ct_manifest_fixtures/discover", NULL,
                           &manifests, &count, &bad, (void *)&a);
    SC_TEST_ASSERT(ok);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT_EQ_U64(bad.count, 2u);
    SC_TEST_ASSERT(bad.messages != NULL);
    SC_TEST_ASSERT(bad.messages[0] != NULL);
    SC_TEST_ASSERT(bad.messages[1] != NULL);
    /* Sorted by id. */
    SC_TEST_ASSERT(mt_cstr_equal(manifests[0].id, "a.gamma"));
    SC_TEST_ASSERT(mt_cstr_equal(manifests[1].id, "m.beta"));
    SC_TEST_ASSERT(mt_cstr_equal(manifests[2].id, "z.alpha"));

    sc_arena_destroy(&a);
}

/* suite_filter restricts the walk to testing/suites/<suite>. */
static void manifest_discover_suite_filter(void)
{
    SC_Arena a;
    TestManifest *manifests = NULL;
    size_t count = 0u;
    DiscoveryErrors bad;
    bool ok;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("suite_root");
    bad.messages = NULL;
    bad.count = 0u;

    SC_TEST_ASSERT(mt_write("suite_root", "loose.ctest",
                            "id = loose.one\nsource = l.c\n"));
    SC_TEST_ASSERT(mt_write("suite_root/testing/suites/alpha", "x.ctest",
                            "id = alpha.one\nsource = x.c\n"));
    SC_TEST_ASSERT(mt_write("suite_root/testing/suites/beta", "y.ctest",
                            "id = beta.one\nsource = y.c\n"));

    ok = manifest_discover("build/ct_manifest_fixtures/suite_root",
                           "alpha", &manifests, &count, &bad,
                           (void *)&a);
    SC_TEST_ASSERT(ok);
    SC_TEST_ASSERT_EQ_U64(count, 1u);
    SC_TEST_ASSERT_EQ_U64(bad.count, 0u);
    SC_TEST_ASSERT(mt_cstr_equal(manifests[0].id, "alpha.one"));

    /* Without a filter the whole root is walked recursively. */
    manifests = NULL;
    count = 0u;
    bad.messages = NULL;
    bad.count = 0u;
    ok = manifest_discover("build/ct_manifest_fixtures/suite_root", NULL,
                           &manifests, &count, &bad, (void *)&a);
    SC_TEST_ASSERT(ok);
    SC_TEST_ASSERT_EQ_U64(count, 3u);
    SC_TEST_ASSERT(mt_cstr_equal(manifests[0].id, "alpha.one"));
    SC_TEST_ASSERT(mt_cstr_equal(manifests[1].id, "beta.one"));
    SC_TEST_ASSERT(mt_cstr_equal(manifests[2].id, "loose.one"));

    sc_arena_destroy(&a);
}

/* A missing root is an I/O error of the root itself (false). */
static void manifest_discover_missing_root(void)
{
    SC_Arena a;
    TestManifest *manifests = NULL;
    size_t count = 0u;
    DiscoveryErrors bad;

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    bad.messages = NULL;
    bad.count = 0u;

    SC_TEST_ASSERT(!manifest_discover(
        "build/ct_manifest_fixtures/no_such_root", NULL, &manifests,
        &count, &bad, (void *)&a));
    SC_TEST_ASSERT_EQ_U64(count, 0u);
    SC_TEST_ASSERT_EQ_U64(bad.count, 0u);

    sc_arena_destroy(&a);
}

/* ------------------------------------------------------------------ */
/* import.properties                                                   */
/* ------------------------------------------------------------------ */

static void import_provenance_round_trip(void)
{
    SC_Arena a;
    static const char content[] =
        "# imported from upstream\n"
        "upstream_repository = https://example.org/csmith\n"
        "upstream_revision = 0b1c4d3e5f60718293a4b5c6d7e8f9a0b1c2d3\n"
        "upstream_license = MIT\n"
        "import_date = 2024-06-01\n"
        "local_patches = none\n";
    const char *text;
    char dir_buf[1024];

    SC_TEST_ASSERT_EQ_U64(sc_arena_init(&a, 0u, 0u), (uint64_t)SC_OK);
    mt_reset_dir("import");

    /* Absent: NULL. */
    SC_TEST_ASSERT(mt_join(dir_buf, sizeof(dir_buf),
                           manifest_fixture_root, "import"));
    SC_TEST_ASSERT(platform_mkdir_recursive(dir_buf));
    SC_TEST_ASSERT(manifest_import_provenance(dir_buf, (void *)&a) ==
                   NULL);

    /* Present and valid: the exact raw contents, arena copied. */
    SC_TEST_ASSERT(mt_write("import", "import.properties", content));
    text = manifest_import_provenance(dir_buf, (void *)&a);
    SC_TEST_ASSERT(text != NULL);
    SC_TEST_ASSERT(mt_cstr_equal(text, content));

    /* Violating the INI discipline: NULL (unknown key). */
    SC_TEST_ASSERT(mt_write("import", "import.properties",
                            "id = not-a-provenance-key\n"));
    SC_TEST_ASSERT(manifest_import_provenance(dir_buf, (void *)&a) ==
                   NULL);

    /* Malformed line: NULL. */
    SC_TEST_ASSERT(mt_write("import", "import.properties",
                            "no equals here\n"));
    SC_TEST_ASSERT(manifest_import_provenance(dir_buf, (void *)&a) ==
                   NULL);

    /* Restored valid file still round trips. */
    SC_TEST_ASSERT(mt_write("import", "import.properties", content));
    text = manifest_import_provenance(dir_buf, (void *)&a);
    SC_TEST_ASSERT(text != NULL);
    SC_TEST_ASSERT(mt_cstr_equal(text, content));

    sc_arena_destroy(&a);
}

/* ------------------------------------------------------------------ */
/* Tags                                                                */
/* ------------------------------------------------------------------ */

static void tags_battery(void)
{
    SC_TEST_ASSERT(ct_tags_contains("pp,macro", "pp"));
    SC_TEST_ASSERT(ct_tags_contains("pp,macro", "macro"));
    SC_TEST_ASSERT(!ct_tags_contains("pp,macro", "mac"));
    SC_TEST_ASSERT(!ct_tags_contains("pp,macro", "p"));
    SC_TEST_ASSERT(ct_tags_contains("pp, macro", "macro"));
    SC_TEST_ASSERT(ct_tags_contains(" pp , macro ", "pp"));
    SC_TEST_ASSERT(ct_tags_contains("single", "single"));
    SC_TEST_ASSERT(!ct_tags_contains("pp,macro", "pp,macro"));
    SC_TEST_ASSERT(ct_tags_contains("a,,b", "b"));
    SC_TEST_ASSERT(!ct_tags_contains(NULL, "pp"));
    SC_TEST_ASSERT(!ct_tags_contains("pp", NULL));
    SC_TEST_ASSERT(!ct_tags_contains("pp", ""));
    SC_TEST_ASSERT(!ct_tags_contains("", "pp"));

    SC_TEST_ASSERT_EQ_U64(ct_tags_count("a,b,c"), 3u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count("a,,b"), 2u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count(" a , b "), 2u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count("single"), 1u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count(""), 0u);
    SC_TEST_ASSERT_EQ_U64(ct_tags_count(" , , "), 0u);
}

/* ------------------------------------------------------------------ */
/* Cleanup                                                             */
/* ------------------------------------------------------------------ */

/* Final case: the fixture root is gone. */
static void manifest_fixture_cleanup(void)
{
    SC_TEST_ASSERT(platform_remove_tree(manifest_fixture_root));
    SC_TEST_ASSERT(!platform_path_exists(manifest_fixture_root));
}

/* ------------------------------------------------------------------ */
/* Table                                                               */
/* ------------------------------------------------------------------ */

const SC_Test sc_manifest_test_table[] = {
    { "manifest/full_key_set_parses", manifest_full_key_set_parses },
    { "manifest/defaults_apply", manifest_defaults_apply },
    { "manifest/comments_and_crlf_parse", manifest_comments_and_crlf_parse },
    { "manifest/status_bad_line", manifest_status_bad_line },
    { "manifest/status_duplicate_key", manifest_status_duplicate_key },
    { "manifest/status_unknown_key", manifest_status_unknown_key },
    { "manifest/status_missing_id", manifest_status_missing_id },
    { "manifest/status_missing_source", manifest_status_missing_source },
    { "manifest/status_xfail_without_reason",
      manifest_status_xfail_without_reason },
    { "manifest/status_bad_kind", manifest_status_bad_kind },
    { "manifest/status_io_error", manifest_status_io_error },
    { "manifest/status_names", manifest_status_names },
    { "manifest/source_resolves_against_directory",
      manifest_source_resolves_against_directory },
    { "manifest/absolute_source_path", manifest_absolute_source_path },
    { "manifest/destroy_clears", manifest_destroy_clears },
    { "manifest/discover_three_good_two_bad",
      manifest_discover_three_good_two_bad },
    { "manifest/discover_suite_filter", manifest_discover_suite_filter },
    { "manifest/discover_missing_root", manifest_discover_missing_root },
    { "manifest/import_provenance_round_trip",
      import_provenance_round_trip },
    { "manifest/tags_battery", tags_battery },
    { "manifest/fixture_cleanup", manifest_fixture_cleanup },
};

const size_t sc_manifest_test_table_count =
    sizeof(sc_manifest_test_table) / sizeof(sc_manifest_test_table[0]);
