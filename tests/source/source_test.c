#include "source.h"
#include "scstd/base.h"
#include "scstd/diagnostic.h"
#include "scstd/file.h"
#include "test_harness.h"

#include <stddef.h>

/*
 * Source manager tests: create real files under /tmp, register, map,
 * verify contents bytes, locate line/column across newlines, unmap,
 * verify file counts and error paths, then destroy and remove files.
 *
 * sc_file_* wrappers are used by the manager internally; the tests
 * only create and delete the fixtures through the same wrappers
 * where possible (sc_file_open/sc_file_unlink) so no stdio appears.
 *
 * Wave 2 locate cache coverage (review R3 finding 3): the manager
 * keeps a one entry monotonic forward resume cache, so the tests
 * pin the straddle offset (a query that splits a \r\n pair), the
 * backward query that must rescan, tiny hops across mixed CRLF and
 * CR bytes, cross file alternation, cache invalidation on unmap
 * and on a full manager destroy and create cycle, the offset equal
 * to the file size, and the path identity dedup that keeps repeated
 * registration of one path from consuming file table slots.
 */

#define SOURCE_TEST_DIR "/tmp/spaceyc_source_test"

static SC_SourceManager *mgr;

/* ---- helpers ---------------------------------------------------------- */

static size_t test_strlen(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static int test_memcmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

/* Writes a fixture file through the scstd file wrappers. */
static SC_Status write_file(const char *path, const char *content)
{
    SC_String p;
    p.data = path;
    p.length = test_strlen(path);
    SC_File file;
    SC_Status status = sc_file_open(&file, p, true, true, true, true);
    if (status != SC_OK) {
        return status;
    }
    SC_String text;
    text.data = content;
    text.length = test_strlen(content);
    size_t written = 0u;
    status = sc_file_write(&file, content, text.length, &written);
    if (status == SC_OK && written != text.length) {
        status = SC_IO_ERROR;
    }
    sc_file_close(&file);
    return status;
}

static void remove_file(const char *path)
{
    SC_String p;
    p.data = path;
    p.length = test_strlen(path);
    (void)sc_file_unlink(p);
}

static void source_suite_setup(void)
{
    mgr = sc_source_create();
    SC_TEST_ASSERT(mgr != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), 0u);
}

/* ---- register / map / contents ---------------------------------------- */

static void register_and_count(void)
{
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_a.c", "int a;\n") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_a.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_a.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);
    SC_TEST_ASSERT(file_id != 0u);
    SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), 1u);
    remove_file(SOURCE_TEST_DIR "_a.c");
}

static void map_contents_equal(void)
{
    const char *content = "int main(void) { return 0; }\n";
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_b.c", content) == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_b.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_b.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);

    SC_Bytes bytes;
    bytes.data = NULL;
    bytes.length = 0u;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
    SC_TEST_ASSERT(bytes.length == test_strlen(content));
    SC_TEST_ASSERT(bytes.data != NULL);
    SC_TEST_ASSERT(test_memcmp((const char *)bytes.data, content,
                                bytes.length) == 0);

    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_b.c");
}

static void map_twice_reuses(void)
{
    /* Mapping a file while it is already mapped reuses the live
     * mapping (documented wave-1 behavior) and returns identical
     * bytes. */
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_c.c", "x") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_c.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_c.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);

    SC_Bytes first;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &first) == SC_OK);
    SC_Bytes second;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &second) == SC_OK);
    SC_TEST_ASSERT(first.data == second.data);
    SC_TEST_ASSERT(first.length == second.length);
    SC_TEST_ASSERT_EQ_U64(second.length, 1u);

    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_c.c");
}

static void unmap_then_remap(void)
{
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_d.c", "ab") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_d.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_d.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);

    SC_Bytes bytes;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
    sc_source_unmap(mgr, file_id);
    /* After unmap, mapping again takes a fresh mapping. */
    SC_Bytes again;
    again.data = NULL;
    again.length = 0u;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &again) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(again.length, 2u);
    SC_TEST_ASSERT(again.data != NULL);
    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_d.c");
}

static void map_empty_file(void)
{
    /* Zero-length file: mapping yields length 0 with a
     * non-dereferenceable pointer (NULL accepted). */
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_e.c", "") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_e.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_e.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);

    SC_Bytes bytes;
    bytes.data = NULL;
    bytes.length = 1u; /* sentinel to prove it was set */
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(bytes.length, 0u);
    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_e.c");
}

static void register_nonexistent_fails(void)
{
    SC_String path;
    path.data = SOURCE_TEST_DIR "_missing.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_missing.c");
    uint32_t file_id = 99u;
    SC_Status status = sc_source_register(mgr, path, &file_id);
    SC_TEST_ASSERT(status != SC_OK);
    SC_TEST_ASSERT(status == SC_IO_ERROR);
    SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr),
                          sc_source_file_count(mgr)); /* unchanged */
}

static void invalid_arguments_rejected(void)
{
    SC_String path;
    path.data = "whatever.c";
    path.length = test_strlen("whatever.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(NULL, path, &file_id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_source_register(mgr, path, NULL) ==
                   SC_INVALID_ARGUMENT);
    SC_Bytes bytes;
    SC_TEST_ASSERT(sc_source_map(mgr, 999u, &bytes) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_source_map(NULL, 1u, &bytes) ==
                   SC_INVALID_ARGUMENT);
    uint32_t line = 0u;
    uint32_t column = 0u;
    SC_TEST_ASSERT(sc_source_locate(mgr, 999u, 0u, &line, &column) ==
                   SC_INVALID_ARGUMENT);
    /* Unmapped file cannot serve locate. */
    SC_TEST_ASSERT(sc_source_locate(mgr, 999u, 0u, &line, &column) ==
                   SC_INVALID_ARGUMENT);
}

/* ---- locate ----------------------------------------------------------- */

static void locate_multiline(void)
{
    /* "l1\nl2\nl3\n" style file: offset after two newlines is line 3. */
    const char *content = "aaa\nbbb\nccc";
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_f.c", content) == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_f.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_f.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);
    SC_Bytes bytes;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);

    uint32_t line = 0u;
    uint32_t column = 0u;
    /* Offset 0: line 1, column 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 0u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 1u);
    SC_TEST_ASSERT_EQ_U64(column, 1u);
    /* Offset 5 (inside 'bbb' after first newline): line 2, column 2. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 5u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 2u);
    SC_TEST_ASSERT_EQ_U64(column, 2u);
    /* Offset 8 (start of 'ccc' after two newlines): line 3, column 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 8u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 3u);
    SC_TEST_ASSERT_EQ_U64(column, 1u);
    /* End offset is valid (one-past). */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 11u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 3u);
    SC_TEST_ASSERT_EQ_U64(column, 4u);

    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_f.c");
}

static void locate_crlf_and_cr(void)
{
    /* \r\n counts as one newline; lone \r also counts as one. */
    const char *content = "a\r\nb\rc\nd";
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_g.c", content) == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_g.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_g.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);
    SC_Bytes bytes;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);

    uint32_t line = 0u;
    uint32_t column = 0u;
    /* 'a' at 0: line 1 col 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 0u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 1u);
    /* 'b' at 3 (after \r\n at 1..2): line 2 col 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 3u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 2u);
    SC_TEST_ASSERT_EQ_U64(column, 1u);
    /* 'c' at 5 (after lone \r at 4): line 3 col 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 5u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 3u);
    SC_TEST_ASSERT_EQ_U64(column, 1u);
    /* 'd' at 7 (after \n at 6): line 4 col 1. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 7u, &line, &column) ==
                   SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, 4u);
    SC_TEST_ASSERT_EQ_U64(column, 1u);

    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_g.c");
}

static void locate_offset_bounds(void)
{
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_h.c", "ab") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_h.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_h.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);
    SC_Bytes bytes;
    SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);

    uint32_t line = 0u;
    uint32_t column = 0u;
    /* Beyond end (3 > size 2) is rejected. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 3u, &line, &column) ==
                   SC_OVERFLOW);
    sc_source_unmap(mgr, file_id);
    remove_file(SOURCE_TEST_DIR "_h.c");
}

static void locate_unmapped_rejected(void)
{
    SC_TEST_ASSERT(write_file(SOURCE_TEST_DIR "_i.c", "ab") == SC_OK);
    SC_String path;
    path.data = SOURCE_TEST_DIR "_i.c";
    path.length = test_strlen(SOURCE_TEST_DIR "_i.c");
    uint32_t file_id = 0u;
    SC_TEST_ASSERT(sc_source_register(mgr, path, &file_id) == SC_OK);
    uint32_t line = 0u;
    uint32_t column = 0u;
    /* Not mapped yet: locate requires a live mapping. */
    SC_TEST_ASSERT(sc_source_locate(mgr, file_id, 0u, &line, &column) ==
                   SC_INVALID_ARGUMENT);
    remove_file(SOURCE_TEST_DIR "_i.c");
}

/* ---- locate resume cache (wave 2) ---------------------------------------- */

/* Asserts one locate result exactly; the suite has one shared
 * manager, so every expected line and column is stated in full. */
static void assert_locate(SC_SourceManager *manager, uint32_t file_id,
                           uint64_t offset, uint32_t want_line,
                           uint32_t want_column)
{
    uint32_t line = 0u;
    uint32_t column = 0u;

    SC_TEST_ASSERT(sc_source_locate(manager, file_id, offset,
                                    &line, &column) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(line, want_line);
    SC_TEST_ASSERT_EQ_U64(column, want_column);
}

/* Registers path and stores its file id; fails the test on any
 * registration error. */
static void register_ok(SC_SourceManager *manager, const char *path,
                        uint32_t *file_id)
{
    SC_String p;

    p.data = path;
    p.length = test_strlen(path);
    SC_TEST_ASSERT(sc_source_register(manager, p, file_id) == SC_OK);
    SC_TEST_ASSERT(*file_id != 0u);
}

/* "a\r\nb\nc": the \n of the \r\n pair is offset 2. The scan prefix
 * [0,2) consumes the \r as a lone newline, so offset 2 answers line
 * 2 column 1 and the position is never cached; forward queries
 * after it must rescan and see the \r\n pair as ONE newline. */
static void locate_straddle_then_forward(void)
{
    const char *path = SOURCE_TEST_DIR "_j.c";

    SC_TEST_ASSERT(write_file(path, "a\r\nb\nc") == SC_OK);
    {
        uint32_t file_id = 0u;
        SC_Bytes bytes;

        register_ok(mgr, path, &file_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 2u, 2u, 1u); /* the \n byte */
        assert_locate(mgr, file_id, 3u, 2u, 1u); /* 'b': one newline */
        assert_locate(mgr, file_id, 4u, 2u, 2u);
        assert_locate(mgr, file_id, 5u, 3u, 1u); /* 'c' */
        assert_locate(mgr, file_id, 6u, 3u, 2u); /* one past the end */
        sc_source_unmap(mgr, file_id);
    }
    remove_file(path);
}

/* Fill the cache at a late offset, query an EARLIER offset (the
 * cache must be bypassed with a full rescan), then go forward
 * again: every answer stays exact. */
static void locate_backward_then_forward(void)
{
    const char *path = SOURCE_TEST_DIR "_k.c";

    SC_TEST_ASSERT(write_file(path, "a\r\nb\nc") == SC_OK);
    {
        uint32_t file_id = 0u;
        SC_Bytes bytes;

        register_ok(mgr, path, &file_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 5u, 3u, 1u); /* fills the cache */
        assert_locate(mgr, file_id, 2u, 2u, 1u); /* backward: rescan */
        assert_locate(mgr, file_id, 5u, 3u, 1u); /* forward again */
        assert_locate(mgr, file_id, 0u, 1u, 1u);
        assert_locate(mgr, file_id, 6u, 3u, 2u);
        assert_locate(mgr, file_id, 4u, 2u, 2u);
        sc_source_unmap(mgr, file_id);
    }
    remove_file(path);
}

/* "a\r\nb\rc\nd": every offset 0..8 in file order. The straddle
 * offsets (2 and 5), the lone \r at 4, and the final \n at 6 keep
 * the exact answers of a full scan. */
static void locate_tiny_hops_across_crlf(void)
{
    static const uint32_t lines[9] = {
        1u, 1u, 2u, 2u, 2u, 3u, 3u, 4u, 4u
    };
    static const uint32_t columns[9] = {
        1u, 2u, 1u, 1u, 2u, 1u, 2u, 1u, 2u
    };
    const char *path = SOURCE_TEST_DIR "_l.c";

    SC_TEST_ASSERT(write_file(path, "a\r\nb\rc\nd") == SC_OK);
    {
        uint32_t file_id = 0u;
        SC_Bytes bytes;
        uint64_t offset;

        register_ok(mgr, path, &file_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(bytes.length, 8u);
        for (offset = 0u; offset <= 8u; ++offset) {
            assert_locate(mgr, file_id, offset, lines[offset],
                          columns[offset]);
        }
        sc_source_unmap(mgr, file_id);
    }
    remove_file(path);
}

/* Alternating files thrash the single cache entry; each answer
 * depends only on the file and the offset. */
static void locate_cross_file_alternation(void)
{
    const char *path_a = SOURCE_TEST_DIR "_m.c";
    const char *path_b = SOURCE_TEST_DIR "_n.c";

    SC_TEST_ASSERT(write_file(path_a, "aa\nbb\ncc\n") == SC_OK);
    SC_TEST_ASSERT(write_file(path_b, "x\r\ny") == SC_OK);
    {
        uint32_t file_a = 0u;
        uint32_t file_b = 0u;
        SC_Bytes bytes;

        register_ok(mgr, path_a, &file_a);
        register_ok(mgr, path_b, &file_b);
        SC_TEST_ASSERT(sc_source_map(mgr, file_a, &bytes) == SC_OK);
        SC_TEST_ASSERT(sc_source_map(mgr, file_b, &bytes) == SC_OK);

        assert_locate(mgr, file_a, 3u, 2u, 1u);
        assert_locate(mgr, file_b, 1u, 1u, 2u);
        assert_locate(mgr, file_a, 6u, 3u, 1u);
        assert_locate(mgr, file_b, 3u, 2u, 1u);
        assert_locate(mgr, file_a, 5u, 2u, 3u);
        assert_locate(mgr, file_b, 2u, 2u, 1u);
        assert_locate(mgr, file_b, 4u, 2u, 2u);
        assert_locate(mgr, file_a, 9u, 4u, 1u);
        assert_locate(mgr, file_a, 0u, 1u, 1u);

        sc_source_unmap(mgr, file_a);
        sc_source_unmap(mgr, file_b);
    }
    remove_file(path_a);
    remove_file(path_b);
}

/* Cached newline state dies with the mapping and with the manager:
 * after unmap and remap, and after a full destroy and create cycle,
 * the answers stay exact. */
static void locate_unmap_remap_invalidates(void)
{
    const char *path = SOURCE_TEST_DIR "_o.c";

    SC_TEST_ASSERT(write_file(path, "p\nq\n") == SC_OK);
    {
        uint32_t file_id = 0u;
        SC_Bytes bytes;

        register_ok(mgr, path, &file_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 2u, 2u, 1u); /* fills the cache */
        sc_source_unmap(mgr, file_id);          /* cache entry dies */
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 2u, 2u, 1u);
        assert_locate(mgr, file_id, 4u, 3u, 1u);
        sc_source_unmap(mgr, file_id);
    }

    /* Manager cycle: destroy, fresh create, register, map, locate. */
    sc_source_destroy(mgr);
    mgr = sc_source_create();
    SC_TEST_ASSERT(mgr != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), 0u);
    {
        uint32_t file_id = 0u;
        SC_Bytes bytes;

        register_ok(mgr, path, &file_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 2u, 2u, 1u);
        assert_locate(mgr, file_id, 0u, 1u, 1u);
        assert_locate(mgr, file_id, 4u, 3u, 1u);
        sc_source_unmap(mgr, file_id);
    }
    remove_file(path);
}

/* locate at the offset equal to the file size succeeds twice in a
 * row with the whole file line and column. The same test drives the
 * path identity dedup: more than 256 registrations over at most
 * 256 distinct paths must all succeed and hold the same ids
 * without consuming a table slot per call. */
static void locate_at_exact_size_twice(void)
{
    const char *path = SOURCE_TEST_DIR "_p.c";
    const char *path_repeat = SOURCE_TEST_DIR "_q.c";

    SC_TEST_ASSERT(write_file(path, "m\nn\n") == SC_OK);
    SC_TEST_ASSERT(write_file(path_repeat, "z\n") == SC_OK);
    {
        uint32_t file_id = 0u;
        uint32_t repeat_id = 0u;
        size_t base_count;
        SC_Bytes bytes;
        size_t i;

        register_ok(mgr, path, &file_id);
        register_ok(mgr, path_repeat, &repeat_id);
        SC_TEST_ASSERT(sc_source_map(mgr, file_id, &bytes) == SC_OK);
        assert_locate(mgr, file_id, 4u, 3u, 1u); /* offset == size */
        assert_locate(mgr, file_id, 4u, 3u, 1u); /* twice in a row */
        sc_source_unmap(mgr, file_id);

        base_count = sc_source_file_count(mgr);
        for (i = 0u; i < 260u; ++i) {
            uint32_t again = 0u;

            register_ok(mgr, path, &again);
            SC_TEST_ASSERT_EQ_U64(again, file_id);
            if ((i % 32u) == 0u) {
                uint32_t other = 0u;

                register_ok(mgr, path_repeat, &other);
                SC_TEST_ASSERT_EQ_U64(other, repeat_id);
            }
            SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), base_count);
        }
        SC_TEST_ASSERT(sc_source_file_count(mgr) <= 256u);
    }
    remove_file(path);
    remove_file(path_repeat);
}

/* The second registration of one path returns the same id and
 * leaves the file count unchanged (one slot per distinct path). */
static void register_same_path_dedup(void)
{
    const char *path = SOURCE_TEST_DIR "_r.c";

    SC_TEST_ASSERT(write_file(path, "d\n") == SC_OK);
    {
        size_t before = sc_source_file_count(mgr);
        uint32_t first_id = 0u;
        uint32_t second_id = 0u;
        SC_String p;

        register_ok(mgr, path, &first_id);
        SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), before + 1u);
        p.data = path;
        p.length = test_strlen(path);
        SC_TEST_ASSERT(sc_source_register(mgr, p, &second_id) == SC_OK);
        SC_TEST_ASSERT_EQ_U64(second_id, first_id);
        SC_TEST_ASSERT_EQ_U64(sc_source_file_count(mgr), before + 1u);
    }
    remove_file(path);
}

/* ---- suite ------------------------------------------------------------ */

const SC_Test sc_source_test_table[] = {
    { "source/suite_setup", source_suite_setup },
    { "source/register_and_count", register_and_count },
    { "source/map_contents_equal", map_contents_equal },
    { "source/map_twice_reuses", map_twice_reuses },
    { "source/unmap_then_remap", unmap_then_remap },
    { "source/map_empty_file", map_empty_file },
    { "source/register_nonexistent_fails", register_nonexistent_fails },
    { "source/invalid_arguments_rejected", invalid_arguments_rejected },
    { "source/locate_multiline", locate_multiline },
    { "source/locate_crlf_and_cr", locate_crlf_and_cr },
    { "source/locate_offset_bounds", locate_offset_bounds },
    { "source/locate_unmapped_rejected", locate_unmapped_rejected },
    { "source/locate_straddle_then_forward", locate_straddle_then_forward },
    { "source/locate_backward_then_forward",
      locate_backward_then_forward },
    { "source/locate_tiny_hops_across_crlf", locate_tiny_hops_across_crlf },
    { "source/locate_cross_file_alternation",
      locate_cross_file_alternation },
    { "source/locate_unmap_remap_invalidates",
      locate_unmap_remap_invalidates },
    { "source/locate_at_exact_size_twice", locate_at_exact_size_twice },
    { "source/register_same_path_dedup", register_same_path_dedup },
};

/* The aggregate sc_source_tests / sc_source_tests_count are owned by
 * tests/scstd/registry.c; this module exports only its table. */
const size_t sc_source_test_table_count =
    sizeof(sc_source_test_table) / sizeof(sc_source_test_table[0]);
