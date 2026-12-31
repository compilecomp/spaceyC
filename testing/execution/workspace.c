/*
 * testing/execution/workspace.c — per-job isolated workspaces
 * (architecture sections 9, 10, 14). Pure platform.c consumer: no OS
 * headers, no stdio, no heap; the command record is assembled in a
 * per-call capture owner arena and written transactionally through
 * platform_write_file.
 */

#include "testing/execution/workspace.h"

#include "testing/execution/capture.h"
#include "testing/include/platform.h"

#include <stddef.h>
#include <stdint.h>

/* Local bounded length (no <string.h>: -Iscstd shadows it). */
static size_t ws_cstr_len(const char *s)
{
    size_t len = 0u;

    if (s == NULL) {
        return 0u;
    }
    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

/* Decimal u64 formatter (no stdio). Writes into buffer and returns
 * the written length (at most 20 digits); returns 0 on a NULL or
 * undersized buffer. */
static size_t ws_format_u64(uint64_t value, char *buffer, size_t capacity)
{
    char digits[20];
    size_t count = 0u;
    size_t used = 0u;

    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));

    if (capacity < count + 1u) {
        return 0u;
    }
    while (count != 0u) {
        buffer[used++] = digits[--count];
    }
    buffer[used] = '\0';
    return used;
}

/* Appends "text" into a path buffer; returns false when it does not
 * fit (buffer stays NUL terminated). */
static bool ws_append(char *buffer, size_t capacity, size_t *used,
                      const char *text)
{
    size_t len = ws_cstr_len(text);

    if (*used + len + 1u > capacity) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        buffer[*used + i] = text[i];
    }
    *used += len;
    buffer[*used] = '\0';
    return true;
}

bool workspace_create(const char *artifacts_root, const char *run_id,
                      uint64_t job_id, char *dir_out, size_t dir_capacity)
{
    char job_name[32];
    size_t job_len;
    size_t needed;

    if (artifacts_root == NULL || run_id == NULL || dir_out == NULL ||
        dir_capacity == 0u || run_id[0] == '\0') {
        return false;
    }

    job_len = ws_format_u64(job_id, job_name, sizeof(job_name));
    if (job_len == 0u) {
        return false;
    }
    /* Zero padded six digit job id (readable artifact trees): the
     * total width is six characters, so the pad shrinks as the id
     * grows (job-000007 ... job-999999, wider ids are unpadded). */
    {
        char padded[8];
        size_t pad = (job_len < 6u) ? 6u - job_len : 0u;

        if (pad + job_len + 1u > sizeof(padded)) {
            return false;
        }
        for (size_t i = 0u; i < pad; ++i) {
            padded[i] = '0';
        }
        for (size_t i = 0u; i < job_len; ++i) {
            padded[pad + i] = job_name[i];
        }
        padded[pad + job_len] = '\0';

        needed = platform_path_join(artifacts_root, "runs", dir_out,
                                    dir_capacity);
        if (dir_capacity == 0u || needed == (size_t)-1 ||
            needed > dir_capacity) {
            return false;
        }
        {
            /* needed counts the terminator; ws_append counts used
             * bytes without it. */
            size_t used = needed - 1u;

            if (!ws_append(dir_out, dir_capacity, &used, "/") ||
                !ws_append(dir_out, dir_capacity, &used, run_id) ||
                !ws_append(dir_out, dir_capacity, &used, "/jobs/") ||
                !ws_append(dir_out, dir_capacity, &used, "job-") ||
                !ws_append(dir_out, dir_capacity, &used, padded)) {
                return false;
            }
        }
    }
    return platform_mkdir_recursive(dir_out);
}

bool workspace_write_command(const char *workspace_dir,
                             const char *const *argv, size_t argc)
{
    CaptureOwner *owner;
    CaptureBuffer buffer;
    char path[WORKSPACE_PATH_MAX];
    size_t needed;

    if (workspace_dir == NULL || (argv == NULL && argc != 0u)) {
        return false;
    }

    owner = capture_owner_create();
    if (owner == NULL) {
        return false;
    }
    capture_buffer_init(&buffer, (size_t)1024u * 1024u);

    for (size_t i = 0u; i < argc; ++i) {
        const char *arg = argv[i];
        size_t len = ws_cstr_len(arg);
        size_t space = 0u;
        char *window;
        size_t done = 0u;

        while (done < len) {
            window = capture_buffer_space(&buffer, owner, &space);
            if (window == NULL) {
                capture_owner_destroy(owner);
                return false;
            }
            if (space > len - done) {
                space = len - done;
            }
            for (size_t j = 0u; j < space; ++j) {
                window[j] = arg[done + j];
            }
            capture_buffer_commit(&buffer, space);
            done += space;
        }
        window = capture_buffer_space(&buffer, owner, &space);
        if (window == NULL || space == 0u) {
            capture_owner_destroy(owner);
            return false;
        }
        window[0] = '\n';
        capture_buffer_commit(&buffer, 1u);
    }

    needed = platform_path_join(workspace_dir, "command.txt", path,
                                sizeof(path));
    if (needed == (size_t)-1 || needed > sizeof(path)) {
        capture_owner_destroy(owner);
        return false;
    }
    {
        char *data;
        size_t size = 0u;
        bool ok;

        data = capture_buffer_finalize(&buffer, owner, &size);
        if (data == NULL) {
            capture_owner_destroy(owner);
            return false;
        }
        ok = platform_write_file(path, data, size);
        capture_owned_destroy(data); /* releases the whole owner */
        return ok;
    }
}

bool workspace_write_capture(const char *workspace_dir, const char *name,
                             const char *data, size_t size)
{
    char path[WORKSPACE_PATH_MAX];
    size_t needed;

    if (workspace_dir == NULL || name == NULL ||
        (data == NULL && size != 0u)) {
        return false;
    }
    needed = platform_path_join(workspace_dir, name, path, sizeof(path));
    if (needed == (size_t)-1 || needed > sizeof(path)) {
        return false;
    }
    return platform_write_file(path, data, size);
}

bool workspace_remove(const char *workspace_dir)
{
    if (workspace_dir == NULL) {
        return false;
    }
    return platform_remove_tree(workspace_dir);
}
