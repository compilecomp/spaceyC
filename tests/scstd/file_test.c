/*
 * POSIX file layer tests (scstd/file.h; design section 4.9).
 *
 * Every path lives under /tmp with the spaceyc_test_ prefix and is
 * unlinked at the end of each test on ALL paths (success and failure
 * alike), so the suite never leaves garbage behind.
 *
 * Coverage: create+write, read-back roundtrip, pread/pwrite at
 * explicit offsets, file_size, truncate grow/shrink, seek+read, temp
 * file creation and unlinkability, rename (old gone, new readable),
 * rename_cstr (NULL operands rejected, C string rename with open
 * verification, missing source an I/O error), mmap roundtrip compared
 * with sc_memcmp, close idempotency, open of a nonexistent file
 * without create, argument validation, fsync+close, and mapping a
 * zero-length file (which must succeed as a {NULL, 0} mapping without
 * ever calling mmap).
 *
 * No stdio, no <string.h> (scstd/string.h shadows it under -Iscstd).
 */

#define _DEFAULT_SOURCE /* readlink(2) for the temp-file name check */
#include "scstd/file.h"
#include "scstd/memory.h"
#include "test_harness.h"

#include <stddef.h>
#include <unistd.h>

/* ---- path helpers ----------------------------------------------------- */

static size_t file_test_strlen(const char *s)
{
    size_t length = 0u;

    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String file_test_str(const char *path)
{
    SC_String s;

    s.data = path;
    s.length = file_test_strlen(path);
    return s;
}

/* Length-explicit slice: for buffers that are not NUL-terminated
 * (e.g. the oversized-prefix regression input). */
static SC_String file_test_str_of(const char *data, size_t length)
{
    SC_String s;

    s.data = data;
    s.length = length;
    return s;
}

static void file_test_unlink_quiet(const char *path)
{
    (void)sc_file_unlink(file_test_str(path));
}

/* ---- tests ----------------------------------------------------------- */

static void file_create_write_read_roundtrip(void)
{
    static const char path[] = "/tmp/spaceyc_test_rw.bin";
    static const char text[] = "spaceyc file layer roundtrip payload";
    SC_File file;
    char buf[64];
    size_t got = 0u;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(file.valid && file.fd >= 0);

    status = sc_file_write(&file, text, file_test_strlen(text), &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, file_test_strlen(text));

    /* Seek to start, then read the bytes back. */
    status = sc_file_seek(&file, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&file, buf, file_test_strlen(text), &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, file_test_strlen(text));
    SC_TEST_ASSERT(sc_memcmp(buf, text, file_test_strlen(text)) == 0);

    /* Reads past EOF are a clean short read, not an error. */
    status = sc_file_seek(&file, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&file, buf, sizeof buf, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, file_test_strlen(text));

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_pread_pwrite_at_offsets(void)
{
    static const char path[] = "/tmp/spaceyc_test_pp.bin";
    SC_File file;
    static const char head[] = "HEAD";
    static const char tail[] = "TAIL";
    char readback[8];
    size_t got = 0u;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);

    /* Sparse write at offset 100 leaves a hole of zeros before it. */
    status = sc_file_pwrite(&file, tail, file_test_strlen(tail), 100u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, file_test_strlen(tail));

    status = sc_file_pwrite(&file, head, file_test_strlen(head), 0u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, file_test_strlen(head));

    uint64_t size = 0u;
    status = sc_file_size(&file, &size);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(size, 100u + file_test_strlen(tail));

    /* pread does not move the implicit position; both offsets read. */
    status = sc_file_pread(&file, readback, 4u, 0u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 4u);
    SC_TEST_ASSERT(sc_memcmp(readback, head, 4u) == 0);

    status = sc_file_pread(&file, readback, 4u, 100u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 4u);
    SC_TEST_ASSERT(sc_memcmp(readback, tail, 4u) == 0);

    /* The hole between them reads as zeros. */
    status = sc_file_pread(&file, readback, 4u, 50u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 4u);
    SC_TEST_ASSERT(sc_memcmp(readback, "\0\0\0\0", 4u) == 0);

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_truncate_grow_and_shrink(void)
{
    static const char path[] = "/tmp/spaceyc_test_trunc.bin";
    SC_File file;
    uint64_t size = 0u;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);

    status = sc_file_write(&file, "0123456789", 10u, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    /* Grow: size becomes 40; the extension is a zero hole. */
    status = sc_file_truncate(&file, 40u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_size(&file, &size);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(size, 40u);

    /* Shrink below the original size. */
    status = sc_file_truncate(&file, 4u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_size(&file, &size);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(size, 4u);

    /* Truncate to zero: an empty but valid file. */
    status = sc_file_truncate(&file, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_size(&file, &size);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(size, 0u);

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_seek_and_read(void)
{
    static const char path[] = "/tmp/spaceyc_test_seek.bin";
    SC_File file;
    static const char text[] = "seek-offset-checked";
    char buf[8];
    size_t got = 0u;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_write(&file, text, file_test_strlen(text), NULL);
    SC_TEST_ASSERT(status == SC_OK);

    /* Positioned read: seek to 5, read 6 bytes ("offset"). */
    status = sc_file_seek(&file, 5u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&file, buf, 6u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 6u);
    SC_TEST_ASSERT(sc_memcmp(buf, "offset", 6u) == 0);

    /* A second read continues from the advanced position. */
    status = sc_file_read(&file, buf, 2u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 2u);
    SC_TEST_ASSERT(sc_memcmp(buf, "-c", 2u) == 0);

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_temp_creation_and_unlink(void)
{
    SC_File temp;
    const char written[] = "temp";
    size_t got = 0u;
    SC_Status status;
    char name[64];
    char probe_buf[8];

    /* directory /tmp, prefix "t": contract shape from the header. */
    status = sc_file_open_temp(&temp, file_test_str("/tmp"), file_test_str("t"));
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(temp.valid && temp.fd >= 0);

    status = sc_file_write(&temp, written, sizeof written - 1u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, sizeof written - 1u);

    /* The temp fd is readable: read the bytes just written back. */
    status = sc_file_seek(&temp, 0u);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&temp, probe_buf, sizeof written - 1u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, sizeof written - 1u);
    SC_TEST_ASSERT(sc_memcmp(probe_buf, written, sizeof written - 1u) == 0);

    /*
     * Unlinkability check: the kernel exposes the created name through
     * /proc/self/fd, so the path is recovered without any new API and
     * removed through the normal unlink path before the fd is closed.
     */
    {
        char fd_path[32];
        size_t n = 0u;
        ssize_t link_len;

        fd_path[0] = '/';
        fd_path[1] = 'p';
        fd_path[2] = 'r';
        fd_path[3] = 'o';
        fd_path[4] = 'c';
        fd_path[5] = '/';
        fd_path[6] = 's';
        fd_path[7] = 'e';
        fd_path[8] = 'l';
        fd_path[9] = 'f';
        fd_path[10] = '/';
        fd_path[11] = 'f';
        fd_path[12] = 'd';
        fd_path[13] = '/';
        n = 14u;
        if (temp.fd >= 10) {
            fd_path[n++] = (char)('0' + (temp.fd / 10));
        }
        if (temp.fd >= 100) {
            fd_path[n++] = (char)('0' + (temp.fd / 100));
        }
        fd_path[n++] = (char)('0' + (temp.fd % 10));
        fd_path[n] = '\0';

        link_len = readlink(fd_path, name, sizeof name - 1u);
        SC_TEST_ASSERT(link_len > 0);
        if (link_len > 0) {
            SC_String path;

            name[link_len] = '\0';
            /* The name lives in /tmp and carries the "t" prefix. */
            SC_TEST_ASSERT(link_len > 5u);
            SC_TEST_ASSERT(sc_memcmp(name, "/tmp/t.", 7u) == 0);

            path.data = name;
            path.length = (size_t)link_len;
            status = sc_file_unlink(path);
            SC_TEST_ASSERT(status == SC_OK);
        }
    }

    sc_file_close(&temp);
    SC_TEST_ASSERT(!temp.valid);
}

static void file_rename_moves(void)
{
    static const char old_path[] = "/tmp/spaceyc_test_old.bin";
    static const char new_path[] = "/tmp/spaceyc_test_new.bin";
    SC_File file;
    SC_Status status;

    file_test_unlink_quiet(old_path);
    file_test_unlink_quiet(new_path);

    status = sc_file_open(&file, file_test_str(old_path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_write(&file, "renamed", 7u, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    sc_file_close(&file);

    status = sc_file_rename(file_test_str(old_path), file_test_str(new_path));
    SC_TEST_ASSERT(status == SC_OK);

    /* Old path is really gone: an open without create must fail. */
    status = sc_file_open(&file, file_test_str(old_path), true, false, false, false);
    SC_TEST_ASSERT(status == SC_IO_ERROR);
    SC_TEST_ASSERT(!file.valid);

    /* New path exists and holds the original bytes. */
    char buf[8];
    size_t got = 0u;
    status = sc_file_open(&file, file_test_str(new_path), true, false, false, false);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&file, buf, 7u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 7u);
    SC_TEST_ASSERT(sc_memcmp(buf, "renamed", 7u) == 0);
    sc_file_close(&file);

    file_test_unlink_quiet(old_path);
    file_test_unlink_quiet(new_path);
}

static void file_map_unmap_roundtrip(void)
{
    static const char path[] = "/tmp/spaceyc_test_map.bin";
    SC_File file;
    static const char pattern[] = "mapped-payload-0123456789";
    const void *mapping = NULL;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_write(&file, pattern, sizeof pattern - 1u, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    /* Map read-only at an unaligned offset: the layer page-aligns. */
    status = sc_file_map(&file, 3u, 10u, false, &mapping);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(mapping != NULL);
    SC_TEST_ASSERT(sc_memcmp(mapping, pattern + 3u, 10u) == 0);
    status = sc_file_unmap(mapping, 10u);
    SC_TEST_ASSERT(status == SC_OK);

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_map_zero_length_file(void)
{
    static const char path[] = "/tmp/spaceyc_test_empty.bin";
    SC_File file;
    const void *mapping = (const void *)0xdead;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);

    /* A fresh file has length 0. */
    uint64_t size = 1u;
    status = sc_file_size(&file, &size);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(size, 0u);

    /*
     * Mapping a length-0 window: mmap(0) is EINVAL on Linux, so the
     * contract is SC_OK with a {NULL, 0} mapping and no mmap call.
     */
    status = sc_file_map(&file, 0u, 0u, false, &mapping);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(mapping == NULL);

    sc_file_close(&file);
    file_test_unlink_quiet(path);
}

static void file_close_idempotent(void)
{
    static const char path[] = "/tmp/spaceyc_test_close.bin";
    SC_File file;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(file.valid);

    sc_file_close(&file);
    SC_TEST_ASSERT(!file.valid && file.fd == -1);
    sc_file_close(&file); /* second close: must be a silent no-op */
    SC_TEST_ASSERT(!file.valid && file.fd == -1);
    sc_file_close(NULL); /* NULL close must not crash either */

    file_test_unlink_quiet(path);
}

static void file_open_nonexistent_fails(void)
{
    SC_File file;
    SC_Status status;

    /* No create, read-only: a missing file is an I/O error. */
    status = sc_file_open(&file, file_test_str("/tmp/spaceyc_test_missing.bin"),
                          true, false, false, false);
    SC_TEST_ASSERT(status == SC_IO_ERROR);
    SC_TEST_ASSERT(!file.valid);

    /* The failure leaves a closed descriptor: close is a no-op. */
    sc_file_close(&file);
    SC_TEST_ASSERT(!file.valid);
}

static void file_invalid_arguments(void)
{
    SC_File file;
    SC_Status status;

    status = sc_file_open(NULL, file_test_str("/tmp/spaceyc_test_inv.bin"),
                          true, true, true, true);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* Neither readable nor writable is rejected. */
    status = sc_file_open(&file, file_test_str("/tmp/spaceyc_test_inv.bin"),
                          false, false, true, true);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* Truncate without write access is rejected. */
    status = sc_file_open(&file, file_test_str("/tmp/spaceyc_test_inv.bin"),
                          true, false, true, true);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* Operations on an invalid handle are rejected, never crash. */
    status = sc_file_read(&file, NULL, 0u, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_write(&file, NULL, 0u, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_seek(&file, 0u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_truncate(&file, 0u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_size(&file, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_fsync(&file);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_flush_close(&file);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* NULL file pointers on operations are rejected. */
    status = sc_file_read(NULL, NULL, 0u, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_map(NULL, 0u, 0u, false, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_unmap(NULL, 0u);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* An absurd offset beyond INT64_MAX is rejected before syscall. */
    status = sc_file_open(&file, file_test_str("/tmp/spaceyc_test_inv.bin"),
                          true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_pwrite(&file, "x", 1u, 0xFFFFFFFFFFFFFFFFu, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_pread(&file, NULL, 0u, 0xFFFFFFFFFFFFFFFFu, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    /* offset itself fits but offset+size would exceed INT64_MAX: the
     * window arithmetic must be prechecked, not wrapped. */
    status = sc_file_pread(&file, NULL, 16u, 0x7FFFFFFFFFFFFFF0u, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_pwrite(&file, "x", 16u, 0x7FFFFFFFFFFFFFF0u, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);

    /* Regression: a path part longer than the bounded scratch buffer
     * (SC_FILE_PATH_MAX) must be REJECTED, never appended with wrapped
     * length arithmetic (the old guard subtracted the part length
     * first and wrapped past the check). */
    {
        static char huge[5000];
        size_t i;
        for (i = 0u; i < sizeof(huge); ++i) {
            huge[i] = 'p';
        }
        status = sc_file_open_temp(&file, file_test_str("/tmp"),
                                   file_test_str_of(huge, sizeof(huge)));
        SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    }
    sc_file_close(&file);
    file_test_unlink_quiet("/tmp/spaceyc_test_inv.bin");
}

static void file_flush_close_on_written_file(void)
{
    static const char path[] = "/tmp/spaceyc_test_fc.bin";
    SC_File file;
    SC_Status status;

    file_test_unlink_quiet(path);
    status = sc_file_open(&file, file_test_str(path), true, true, true, true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_write(&file, "durable", 7u, NULL);
    SC_TEST_ASSERT(status == SC_OK);

    /* fsync + close in one call: OK on a healthy writable file. */
    status = sc_file_flush_close(&file);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT(!file.valid && file.fd == -1);

    file_test_unlink_quiet(path);
}

/*
 * C4 (scstd/file.h wave 3 addition): sc_file_rename_cstr renames
 * over two caller owned NUL terminated C strings. NULL operands
 * are rejected with SC_INVALID_ARGUMENT (the header contract).
 */
static void file_rename_cstr_null_args(void)
{
    SC_Status status;

    status = sc_file_rename_cstr(NULL, "/tmp/spaceyc_test_cstr_to.bin");
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_rename_cstr("/tmp/spaceyc_test_cstr_from.bin", NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
    status = sc_file_rename_cstr(NULL, NULL);
    SC_TEST_ASSERT(status == SC_INVALID_ARGUMENT);
}

/*
 * C4: a created file renames to a new name in the same directory
 * (the publication shape of the -E output commit path): the old
 * path is gone (an open without create fails) and the new path
 * holds the original bytes.
 */
static void file_rename_cstr_moves(void)
{
    static const char old_path[] = "/tmp/spaceyc_test_cstr_old.bin";
    static const char new_path[] = "/tmp/spaceyc_test_cstr_new.bin";
    SC_File file;
    SC_Status status;
    char buf[12];
    size_t got = 0u;

    file_test_unlink_quiet(old_path);
    file_test_unlink_quiet(new_path);

    status = sc_file_open(&file, file_test_str(old_path), true, true, true,
                          true);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_write(&file, "cstr-renamed", 12u, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    sc_file_close(&file);

    status = sc_file_rename_cstr(old_path, new_path);
    SC_TEST_ASSERT(status == SC_OK);

    /* Old path is really gone: an open without create must fail. */
    status = sc_file_open(&file, file_test_str(old_path), true, false,
                          false, false);
    SC_TEST_ASSERT(status == SC_IO_ERROR);
    SC_TEST_ASSERT(!file.valid);

    /* New path exists and holds the original bytes. */
    status = sc_file_open(&file, file_test_str(new_path), true, false,
                          false, false);
    SC_TEST_ASSERT(status == SC_OK);
    status = sc_file_read(&file, buf, 12u, &got);
    SC_TEST_ASSERT(status == SC_OK);
    SC_TEST_ASSERT_EQ_U64(got, 12u);
    SC_TEST_ASSERT(sc_memcmp(buf, "cstr-renamed", 12u) == 0);
    sc_file_close(&file);

    file_test_unlink_quiet(old_path);
    file_test_unlink_quiet(new_path);
}

/*
 * C4: a nonexistent source path is an I/O error (rename(2)
 * ENOENT), and the failed rename must not create the target.
 */
static void file_rename_cstr_missing_source(void)
{
    static const char missing[] = "/tmp/spaceyc_test_cstr_missing.bin";
    static const char target[] = "/tmp/spaceyc_test_cstr_target.bin";
    SC_File file;
    SC_Status status;

    file_test_unlink_quiet(missing);
    file_test_unlink_quiet(target);

    status = sc_file_rename_cstr(missing, target);
    SC_TEST_ASSERT(status == SC_IO_ERROR);

    /* No target was created by the failed rename. */
    status = sc_file_open(&file, file_test_str(target), true, false, false,
                          false);
    SC_TEST_ASSERT(status == SC_IO_ERROR);
    SC_TEST_ASSERT(!file.valid);

    file_test_unlink_quiet(missing);
    file_test_unlink_quiet(target);
}

/* ---- table ------------------------------------------------------------ */

const SC_Test sc_file_test_table[] = {
    {"file/create_write_read_roundtrip", file_create_write_read_roundtrip},
    {"file/pread_pwrite_at_offsets", file_pread_pwrite_at_offsets},
    {"file/truncate_grow_and_shrink", file_truncate_grow_and_shrink},
    {"file/seek_and_read", file_seek_and_read},
    {"file/temp_creation", file_temp_creation_and_unlink},
    {"file/rename_moves", file_rename_moves},
    {"file/rename_cstr_null_args", file_rename_cstr_null_args},
    {"file/rename_cstr_moves", file_rename_cstr_moves},
    {"file/rename_cstr_missing_source", file_rename_cstr_missing_source},
    {"file/map_unmap_roundtrip", file_map_unmap_roundtrip},
    {"file/map_zero_length_file", file_map_zero_length_file},
    {"file/close_idempotent", file_close_idempotent},
    {"file/open_nonexistent_fails", file_open_nonexistent_fails},
    {"file/invalid_arguments", file_invalid_arguments},
    {"file/flush_close_written_file", file_flush_close_on_written_file},
};

const size_t sc_file_test_table_count =
    sizeof sc_file_test_table / sizeof sc_file_test_table[0];
