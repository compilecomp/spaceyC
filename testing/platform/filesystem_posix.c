/*
 * testing/platform/filesystem_posix.c — POSIX filesystem services
 * behind the platform boundary (platform.h; architecture section 6).
 *
 * Host OS headers are permitted only in testing/platform sources; this
 * file is one of them. Rules honored here (design.md 4.9):
 *
 *  - No buffered stdio anywhere: open/read/write/close only, with
 *    partial-read/partial-write and EINTR handling; descriptors have
 *    explicit ownership and are closed on every error path.
 *  - Writes that publish a file are transactional: data is written to
 *    a uniquely named temporary in the destination directory, fsynced,
 *    and renamed over the destination; a pre-existing destination
 *    survives any failed write, and the temporary is unlinked on every
 *    failure path.
 *  - remove_tree is iterative (ACS forbids recursion): an explicit
 *    offset stack with a bounded depth (64) re-descends after every
 *    subdirectory removal; a path window of 4096 bytes is reused for
 *    every operation (no per-entry allocations).
 *  - platform_path_join is bounds checked, returns the full needed
 *    length, and never touches stdio.
 *
 * NOTE: <string.h> is deliberately not included: with -Iscstd it
 * resolves to the scstd string module; small local helpers replace
 * strlen here (the arena.c precedent).
 */

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "scstd/arena.h"
#include "scstd/file.h"
#include "scstd/memory.h"
#include "testing/include/platform.h"
#include "testing/platform/platform_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <stddef.h>
#include <stdint.h>

#define FSP_PATH_WINDOW ((size_t)4096u)
#define FSP_REMOVE_MAX_DEPTH ((size_t)64u)
#define FSP_COPY_CHUNK ((size_t)8192u)

/* ------------------------------------------------------------------ */
/* Local helpers                                                       */
/* ------------------------------------------------------------------ */

static size_t fsp_cstr_len(const char *s)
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

/* Copies src into dst; returns false when it does not fit. */
static bool fsp_copy_bounded(char *dst, size_t capacity, const char *src)
{
    size_t i = 0u;

    while (src[i] != '\0') {
        if (i + 1u >= capacity) {
            return false;
        }
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return true;
}

static bool fsp_stat(const char *path, struct stat *out)
{
    return stat(path, out) == 0;
}

/* write-all loop with EINTR and partial-write retry. */
static bool fsp_write_all(int fd, const char *data, size_t size)
{
    size_t done = 0u;

    while (done < size) {
        ssize_t written = write(fd, data + done, size - done);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (written == 0) {
            return false;
        }
        done += (size_t)written;
    }
    return true;
}

/* One mkdir that tolerates EEXIST only for directories. */
static bool fsp_mkdir_one(const char *path)
{
    int rc;

    do {
        rc = mkdir(path, 0777);
    } while (rc != 0 && errno == EINTR);

    if (rc == 0) {
        return true;
    }
    if (errno == EEXIST) {
        struct stat st;

        return fsp_stat(path, &st) && S_ISDIR(st.st_mode);
    }
    return false;
}

/* Unique temporary name in the destination directory. */
static bool fsp_temp_name(char *window, size_t capacity,
                          const char *destination, const char *tag)
{
    static unsigned long seq;
    char digits[32];
    size_t used = 0u;
    size_t dlen = fsp_cstr_len(destination);
    unsigned long value;
    size_t digit_count = 0u;
    size_t i;

    /* Find the last '/' of the destination; the directory is the
     * prefix (the root itself when there is no slash). */
    size_t cut = dlen;

    while (cut > 0u && destination[cut - 1u] != '/') {
        --cut;
    }

    if (cut + 1u > capacity) {
        return false;
    }
    for (i = 0u; i < cut; ++i) {
        window[used++] = destination[i];
    }

    value = (unsigned long)getpid() * 1000003ul + seq;
    ++seq;
    do {
        digits[digit_count++] = (char)('0' + (value % 10ul));
        value /= 10ul;
    } while (value != 0ul && digit_count < sizeof(digits));

    for (i = 0u; i + 1u < sizeof(".tmp-") && used < capacity; ++i) {
        static const char prefix[] = ".tmp-";

        window[used++] = prefix[i];
    }
    while (digit_count != 0u && used < capacity) {
        window[used++] = digits[--digit_count];
    }
    for (i = 0u; tag[i] != '\0' && used + 1u < capacity; ++i) {
        window[used++] = tag[i];
    }
    if (used + 1u > capacity) {
        return false;
    }
    window[used++] = '\0';
    return true;
}

/* ------------------------------------------------------------------ */
/* Simple queries                                                      */
/* ------------------------------------------------------------------ */

bool fsp_path_exists(const char *path)
{
    struct stat st;

    if (path == NULL) {
        return false;
    }
    return fsp_stat(path, &st);
}

bool fsp_is_directory(const char *path)
{
    struct stat st;

    if (path == NULL) {
        return false;
    }
    return fsp_stat(path, &st) && S_ISDIR(st.st_mode);
}

bool fsp_file_size(const char *path, uint64_t *size_out)
{
    struct stat st;

    if (path == NULL || size_out == NULL) {
        return false;
    }
    *size_out = 0u;
    if (!fsp_stat(path, &st) || S_ISDIR(st.st_mode)) {
        return false;
    }
    *size_out = (uint64_t)st.st_size;
    return true;
}

/* ------------------------------------------------------------------ */
/* mkdir -p                                                            */
/* ------------------------------------------------------------------ */

bool fsp_mkdir_recursive(const char *path)
{
    char window[FSP_PATH_WINDOW];
    size_t len;
    size_t i = 0u;
    size_t cut;

    if (path == NULL || path[0] == '\0') {
        return false;
    }
    if (!fsp_copy_bounded(window, sizeof(window), path)) {
        return false;
    }
    len = fsp_cstr_len(window);
    if (window[0] == '/') {
        i = 1u;
    }

    for (cut = i; cut <= len; ++cut) {
        char saved;

        if (cut != len && window[cut] != '/') {
            continue;
        }
        if (cut == i) {
            /* Empty component (leading, doubled, or trailing slash). */
            i = cut + 1u;
            continue;
        }
        saved = window[cut];
        window[cut] = '\0';
        if (!fsp_mkdir_one(window)) {
            return false;
        }
        window[cut] = saved;
        i = cut + 1u;
    }
    return fsp_is_directory(path);
}

/* ------------------------------------------------------------------ */
/* remove_tree (iterative)                                             */
/* ------------------------------------------------------------------ */

bool fsp_remove_tree(const char *path)
{
    char window[FSP_PATH_WINDOW];
    size_t offsets[FSP_REMOVE_MAX_DEPTH];
    size_t depth = 0u;
    size_t length;

    if (path == NULL) {
        return false;
    }
    if (!fsp_path_exists(path)) {
        return true; /* missing entries count as removed */
    }
    if (!fsp_is_directory(path)) {
        return fsp_unlink(path);
    }
    if (!fsp_copy_bounded(window, sizeof(window), path)) {
        return false;
    }
    length = fsp_cstr_len(window);
    /* Normalize trailing slashes (but keep the root "/"). */
    while (length > 1u && window[length - 1u] == '/') {
        window[--length] = '\0';
    }

    for (;;) {
        DIR *dir = opendir(window);
        struct dirent *entry;
        bool descended = false;

        if (dir == NULL) {
            return false;
        }
        while ((entry = readdir(dir)) != NULL) {
            const char *name = entry->d_name;
            size_t name_len;
            size_t child_length;
            bool child_is_dir;

            if ((name[0] == '.' && name[1] == '\0') ||
                (name[0] == '.' && name[1] == '.' && name[2] == '\0')) {
                continue;
            }
            name_len = fsp_cstr_len(name);
            child_length = length + 1u + name_len;
            if (child_length + 1u > sizeof(window)) {
                (void)closedir(dir);
                return false;
            }
            window[length] = '/';
            for (size_t i = 0u; i <= name_len; ++i) {
                window[length + 1u + i] = name[i];
            }

#ifdef DT_DIR
            if (entry->d_type == DT_DIR) {
                child_is_dir = true;
            } else if (entry->d_type == DT_UNKNOWN) {
                struct stat st;

                child_is_dir = fsp_stat(window, &st) && S_ISDIR(st.st_mode);
            } else {
                child_is_dir = false;
            }
#else
            {
                struct stat st;

                child_is_dir = fsp_stat(window, &st) && S_ISDIR(st.st_mode);
            }
#endif
            if (child_is_dir) {
                if (depth >= FSP_REMOVE_MAX_DEPTH) {
                    (void)closedir(dir);
                    return false;
                }
                offsets[depth++] = length;
                length = child_length;
                descended = true;
                break; /* rescan starts at the child directory */
            }
            if (unlink(window) != 0 && errno != ENOENT) {
                (void)closedir(dir);
                return false;
            }
        }
        (void)closedir(dir);

        if (descended) {
            continue;
        }
        /*
         * Reset window to the DIRECTORY path before the rmdir (the
         * workspace self test found the bug, review board W4-R2
         * round 2): the unlink loop leaves window holding the LAST
         * CHILD path, so the rmdir targeted an already-unlinked file
         * (ENOENT was tolerated and the directory survived; ENOTDIR
         * surfaced as a false failure) instead of the directory
         * itself.
         */
        window[length] = '\0';
        if (rmdir(window) != 0 && errno != ENOENT) {
            return false;
        }
        if (depth == 0u) {
            return true; /* the requested root is gone */
        }
        length = offsets[--depth];
        window[length] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* Transactional writes and copies                                     */
/* ------------------------------------------------------------------ */

bool fsp_copy_file(const char *from, const char *to)
{
    char temp[FSP_PATH_WINDOW];
    char chunk[FSP_COPY_CHUNK];
    struct stat st;
    int src = -1;
    int dst = -1;
    bool ok = false;

    if (from == NULL || to == NULL) {
        return false;
    }
    do {
        src = open(from, O_RDONLY);
    } while (src < 0 && errno == EINTR);
    if (src < 0) {
        return false;
    }
    if (fstat(src, &st) != 0 || S_ISDIR(st.st_mode)) {
        (void)close(src);
        return false;
    }
    if (!fsp_temp_name(temp, sizeof(temp), to, "-copy")) {
        (void)close(src);
        return false;
    }
    do {
        dst = open(temp, O_WRONLY | O_CREAT | O_EXCL,
                   st.st_mode & 0777);
    } while (dst < 0 && errno == EINTR);
    if (dst < 0) {
        (void)close(src);
        return false;
    }

    for (;;) {
        ssize_t got;

        do {
            got = read(src, chunk, sizeof(chunk));
        } while (got < 0 && errno == EINTR);
        if (got < 0) {
            goto out;
        }
        if (got == 0) {
            break;
        }
        if (!fsp_write_all(dst, chunk, (size_t)got)) {
            goto out;
        }
    }
    if (fsync(dst) != 0) {
        goto out;
    }
    if (close(dst) != 0) {
        dst = -1;
        goto out_noclose;
    }
    dst = -1;
    if (sc_file_rename_cstr(temp, to) != SC_OK) {
        goto out_noclose;
    }
    ok = true;
    goto out_noclose;

out:
    (void)close(dst);
    dst = -1;
out_noclose:
    if (dst >= 0) {
        (void)close(dst);
    }
    (void)close(src);
    if (!ok) {
        (void)unlink(temp);
    }
    return ok;
}

bool fsp_write_file(const char *path, const void *data, size_t size)
{
    char temp[FSP_PATH_WINDOW];
    int dst = -1;
    bool ok = false;

    if (path == NULL || (data == NULL && size != 0u)) {
        return false;
    }
    if (!fsp_temp_name(temp, sizeof(temp), path, "-write")) {
        return false;
    }
    do {
        dst = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0666);
    } while (dst < 0 && errno == EINTR);
    if (dst < 0) {
        return false;
    }
    if (!fsp_write_all(dst, (const char *)data, size)) {
        goto out;
    }
    if (fsync(dst) != 0) {
        goto out;
    }
    if (close(dst) != 0) {
        dst = -1;
        goto out_unlink;
    }
    dst = -1;
    if (sc_file_rename_cstr(temp, path) != SC_OK) {
        goto out_unlink;
    }
    ok = true;
    goto out_unlink;

out:
    (void)close(dst);
out_unlink:
    if (!ok) {
        (void)unlink(temp);
    }
    return ok;
}

bool fsp_append_file(const char *path, const void *data, size_t size)
{
    int fd = -1;

    if (path == NULL || (data == NULL && size != 0u)) {
        return false;
    }
    do {
        fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0666);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return false;
    }
    if (!fsp_write_all(fd, (const char *)data, size)) {
        (void)close(fd);
        return false;
    }
    return close(fd) == 0;
}

/* ------------------------------------------------------------------ */
/* Reads                                                               */
/* ------------------------------------------------------------------ */

/*
 * fsp_read_file: raw whole-file read loop into a growing arena
 * window (the documented platform_read_file resolution — the arena is
 * the CALLER's; platform.c passes its internal read arena, and no
 * malloc exists under testing/). Growth follows the capture recipe:
 * the window starts at 4 KiB, doubles, and copies the committed bytes
 * forward (sc_memcpy; superseded windows die with the arena). The
 * payload is NUL terminated; *size_out excludes the terminator.
 *
 * The loop reads through a bounded stack chunk (FSP_COPY_CHUNK), so
 * no read ever asks the window for more space than one chunk
 * regardless of the doubling schedule. PLATFORM_READ_MAX_BYTES is a
 * per-file bound: a larger file fails with EFBIG instead of being
 * silently truncated (platform.c documents the accumulation
 * limitation of the internal read arena).
 */
typedef struct {
    char *window;
    size_t capacity;
    size_t total;
} FspReadWindow;

#define FSP_READ_FIRST_WINDOW ((size_t)4096u)

/* Grows the window by doubling, clamped to the read bound. Returns
 * false on arena exhaustion or when the bound leaves no space. */
static bool fsp_read_grow(FspReadWindow *w, SC_Arena *arena)
{
    size_t capacity = FSP_READ_FIRST_WINDOW;
    char *window;

    if (w->window != NULL) {
        if (w->capacity > (SIZE_MAX >> 1)) {
            return false; /* doubling would overflow */
        }
        capacity = w->capacity * 2u;
    }
    if (w->window != NULL && w->capacity >= PLATFORM_READ_MAX_BYTES) {
        return false; /* bound reached */
    }
    if (capacity > PLATFORM_READ_MAX_BYTES) {
        capacity = PLATFORM_READ_MAX_BYTES;
    }

    window = (char *)sc_arena_alloc(arena, capacity + 1u, (size_t)16u);
    if (window == NULL) {
        return false;
    }
    if (w->total != 0u) {
        (void)sc_memcpy(window, w->window, w->total);
    }
    w->window = window;
    w->capacity = capacity;
    return true;
}

int fsp_read_file(const char *path, SC_Arena *arena, char **data_out,
                  size_t *size_out)
{
    char chunk[FSP_COPY_CHUNK];
    FspReadWindow w = {NULL, 0u, 0u};
    int fd = -1;

    if (path == NULL || arena == NULL || data_out == NULL ||
        size_out == NULL) {
        return EINVAL;
    }
    *data_out = NULL;
    *size_out = 0u;

    do {
        fd = open(path, O_RDONLY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return errno;
    }

    for (;;) {
        size_t space;
        size_t got = 0u;
        int rc;

        if (w.window == NULL || w.total >= w.capacity) {
            if (w.capacity < PLATFORM_READ_MAX_BYTES) {
                if (!fsp_read_grow(&w, arena)) {
                    (void)close(fd);
                    return ENOMEM;
                }
            } else {
                /* Window is at the bound: one probe byte decides
                 * between "file ended exactly at the bound" and a
                 * genuinely oversized file. */
                rc = platform_internal_read_fd(fd, chunk, 1u, &got);
                if (rc != 0) {
                    (void)close(fd);
                    return rc;
                }
                if (got != 0u) {
                    (void)close(fd);
                    return EFBIG;
                }
                w.window[w.total] = '\0';
                (void)close(fd);
                *data_out = w.window;
                *size_out = w.total;
                return 0;
            }
        }
        space = w.capacity - w.total;
        if (space > sizeof(chunk)) {
            space = sizeof(chunk);
        }
        rc = platform_internal_read_fd(fd, chunk, space, &got);
        if (rc != 0) {
            (void)close(fd);
            return rc;
        }
        if (got == 0u) {
            w.window[w.total] = '\0';
            (void)close(fd);
            *data_out = w.window;
            *size_out = w.total;
            return 0;
        }
        (void)sc_memcpy(w.window + w.total, chunk, got);
        w.total += got;
    }
}

/* ------------------------------------------------------------------ */
/* Directory listing and unlink                                        */
/* ------------------------------------------------------------------ */

bool fsp_list_directory(const char *path, PlatformDirVisitor visitor,
                        void *user)
{
    DIR *dir;
    struct dirent *entry;
    char window[FSP_PATH_WINDOW];
    size_t length;

    if (path == NULL || visitor == NULL) {
        return false;
    }
    dir = opendir(path);
    if (dir == NULL) {
        return false;
    }
    if (!fsp_copy_bounded(window, sizeof(window), path)) {
        (void)closedir(dir);
        return false;
    }
    length = fsp_cstr_len(window);
    if (length != 0u && window[length - 1u] == '/') {
        --length; /* the separator is re-added below */
    }

    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        size_t name_len = fsp_cstr_len(name);
        bool is_dir;

        if ((name[0] == '.' && name[1] == '\0') ||
            (name[0] == '.' && name[1] == '.' && name[2] == '\0')) {
            continue;
        }
        if (length + 1u + name_len + 1u > sizeof(window)) {
            (void)closedir(dir);
            return false;
        }
        window[length] = '/';
        for (size_t i = 0u; i <= name_len; ++i) {
            window[length + 1u + i] = name[i];
        }

#ifdef DT_DIR
        if (entry->d_type == DT_DIR) {
            is_dir = true;
        } else if (entry->d_type == DT_UNKNOWN) {
            struct stat st;

            is_dir = fsp_stat(window, &st) && S_ISDIR(st.st_mode);
        } else {
            is_dir = false;
        }
#else
        {
            struct stat st;

            is_dir = fsp_stat(window, &st) && S_ISDIR(st.st_mode);
        }
#endif
        if (!visitor(name, is_dir, user)) {
            break; /* visitor aborts the walk; the listing itself worked */
        }
    }
    (void)closedir(dir);
    return true;
}

bool fsp_unlink(const char *path)
{
    if (path == NULL) {
        return false;
    }
    if (unlink(path) == 0 || errno == ENOENT) {
        return true;
    }
    return rmdir(path) == 0 || errno == ENOENT;
}

/* ------------------------------------------------------------------ */
/* Executable probe                                                    */
/* ------------------------------------------------------------------ */

int platform_internal_executable_errno(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return ENOENT;
    }
    if (access(path, X_OK) == 0) {
        return 0;
    }
    return errno;
}

/* ------------------------------------------------------------------ */
/* path_join                                                           */
/* ------------------------------------------------------------------ */

size_t platform_path_join(const char *dir, const char *name,
                          char *buffer, size_t capacity)
{
    size_t dlen;
    size_t nlen;
    size_t needed;
    size_t used = 0u;
    bool separator;
    size_t i;

    if (capacity == 0u) {
        return (size_t)-1;
    }
    if (buffer == NULL || dir == NULL || name == NULL) {
        buffer[0] = '\0';
        return (size_t)-1;
    }
    dlen = fsp_cstr_len(dir);
    nlen = fsp_cstr_len(name);
    separator = !(dlen == 0u || dir[dlen - 1u] == '/');
    needed = dlen + (separator ? 1u : 0u) + nlen + 1u;

    for (i = 0u; i < dlen && used + 1u < capacity; ++i) {
        buffer[used++] = dir[i];
    }
    if (separator && used + 1u < capacity) {
        buffer[used++] = '/';
    }
    for (i = 0u; i < nlen && used + 1u < capacity; ++i) {
        buffer[used++] = name[i];
    }
    buffer[used] = '\0';
    return needed;
}
