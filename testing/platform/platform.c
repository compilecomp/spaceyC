/*
 * testing/platform/platform.c — the platform dispatcher
 * (c23-compiler-testing-architecture.md section 6).
 *
 * This file is one of the only four files in the tree permitted to
 * include host OS headers (with platform_internal.h, filesystem_posix.c,
 * clock_posix.c, process_posix.c). It implements:
 *
 *  - the public platform.h surface by delegating filesystem services
 *    to filesystem_posix.c (fsp_*) and clock/environment services to
 *    clock_posix.c (clk_*); the process pool primitives live in
 *    testing/execution/process.c;
 *  - the raw console writers (write(2) loops, EINTR and partial-write
 *    retry, EPIPE tolerated on stdout so a closed pager or pipe never
 *    fails a run; EPIPE on stderr is reported as a write failure);
 *  - the anonymous owner-page mapping used by the capture ownership
 *    protocol and by the process pool (the same mmap channel the
 *    scstd arena uses internally; no libc heap exists under testing/);
 *  - the poll/sleep/reap/kill primitives declared in
 *    platform_internal.h.
 *
 * SIGPIPE policy: the harness never installs signal handlers, but the
 * console writers promise EPIPE (not death) on a broken pipe, so
 * SIGPIPE is ignored lazily on first use (idempotent, single
 * threaded harness).
 */

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "scstd/arena.h"
#include "testing/include/platform.h"
#include "testing/platform/platform_internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Filesystem delegation (filesystem_posix.c)                          */
/* ------------------------------------------------------------------ */

bool platform_path_exists(const char *path)
{
    return fsp_path_exists(path);
}

bool platform_is_directory(const char *path)
{
    return fsp_is_directory(path);
}

bool platform_file_size(const char *path, uint64_t *size_out)
{
    return fsp_file_size(path, size_out);
}

bool platform_mkdir_recursive(const char *path)
{
    return fsp_mkdir_recursive(path);
}

bool platform_remove_tree(const char *path)
{
    return fsp_remove_tree(path);
}

bool platform_copy_file(const char *from, const char *to)
{
    return fsp_copy_file(from, to);
}

bool platform_write_file(const char *path, const void *data, size_t size)
{
    return fsp_write_file(path, data, size);
}

bool platform_append_file(const char *path, const void *data, size_t size)
{
    return fsp_append_file(path, data, size);
}

bool platform_unlink(const char *path)
{
    return fsp_unlink(path);
}

/*
 * platform_read_file resolution (the frozen platform.h contract has
 * no destroy parameter and no arena parameter for read results, and
 * no malloc exists under testing/): the platform layer owns ONE
 * internal SC_Arena, initialized lazily on first use with hints
 * (0, 0), and read results accumulate in it for the harness process
 * lifetime. fsp_read_file grows a doubling window inside that arena.
 *
 * Documented limitation (bounded harness use): results are not
 * individually reclaimable — arenas free only as a whole. Total
 * retention is bounded by PLATFORM_READ_MAX_BYTES per file times the
 * number of files the harness reads; a caller that must keep data
 * across many reads copies it into its own storage. A read larger
 * than the per-file bound fails with EFBIG instead of truncating
 * silently.
 */

static SC_Arena platform_read_arena;
static bool platform_read_arena_ready;

bool platform_read_file(const char *path, char **data_out,
                        size_t *size_out)
{
    int rc;

    if (path == NULL || data_out == NULL || size_out == NULL) {
        return false;
    }
    *data_out = NULL;
    *size_out = 0u;

    if (!platform_read_arena_ready) {
        if (sc_arena_init(&platform_read_arena, 0u, 0u) != SC_OK) {
            return false;
        }
        platform_read_arena_ready = true;
    }

    rc = fsp_read_file(path, &platform_read_arena, data_out, size_out);
    if (rc != 0) {
        *data_out = NULL;
        *size_out = 0u;
        return false;
    }
    return true;
}

/*
 * Compatibility release channel for platform_read_file results.
 * Under the internal-arena resolution above, read results are not
 * individually reclaimable (arenas free only as a whole), so this
 * call releases NOTHING: it exists so consumers coded against a
 * per-result release channel (testing/storage/failure_store.c)
 * still link and stay correct under the documented accumulation
 * contract. Callers that must bound retention copy out of the
 * result and treat the platform arena as a cache.
 */
void platform_internal_read_release(char *data)
{
    (void)data; /* accumulation contract: nothing to release */
}

bool platform_list_directory(const char *path,
                             PlatformDirVisitor visitor, void *user)
{
    return fsp_list_directory(path, visitor, user);
}

/* ------------------------------------------------------------------ */
/* Clock/environment delegation (clock_posix.c)                        */
/* ------------------------------------------------------------------ */

uint64_t platform_monotonic_ms(void)
{
    return clk_monotonic_ms();
}

uint64_t platform_epoch_ms(void)
{
    return clk_epoch_ms();
}

size_t platform_format_utc_stamp(uint64_t epoch_ms, char *buffer,
                                 size_t capacity)
{
    return clk_format_utc_stamp(epoch_ms, buffer, capacity);
}

const char *platform_getenv(const char *name)
{
    return clk_getenv(name);
}

uint64_t platform_process_id(void)
{
    return clk_process_id();
}

/* ------------------------------------------------------------------ */
/* Console writers                                                     */
/* ------------------------------------------------------------------ */

/* Idempotent lazy SIGPIPE ignore (single threaded harness). */
static void platform_ensure_sigpipe_ignored(void)
{
    static bool done;

    if (!done) {
        done = true;
        (void)signal(SIGPIPE, SIG_IGN);
    }
}

static bool platform_write_fd(int fd, const char *data, size_t size,
                              bool tolerate_epipe)
{
    const char *cursor = data;
    size_t remaining = size;

    platform_ensure_sigpipe_ignored();

    while (remaining != 0u) {
        ssize_t written = write(fd, cursor, remaining);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EPIPE && tolerate_epipe) {
                return true; /* closed consumer: not a run failure */
            }
            return false;
        }
        if (written == 0) {
            return false;
        }
        cursor += written;
        remaining -= (size_t)written;
    }
    return true;
}

bool platform_write_stdout(const char *data, size_t size)
{
    if (data == NULL) {
        return size == 0u;
    }
    return platform_write_fd(1, data, size, true);
}

bool platform_write_stderr(const char *data, size_t size)
{
    if (data == NULL) {
        return size == 0u;
    }
    return platform_write_fd(2, data, size, false);
}

/* ------------------------------------------------------------------ */
/* Owner-page mapping                                                  */
/* ------------------------------------------------------------------ */

void *platform_internal_map(size_t size)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t mapped;

    if (size == 0u || page == 0u) {
        return NULL;
    }
    mapped = (size + (page - 1u)) & ~(page - 1u);
    if (mapped < size) {
        return NULL; /* overflow round-up */
    }
    {
        void *addr = mmap(NULL, mapped, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

        /*
         * mmap failure is MAP_FAILED ((void *)-1), NOT NULL (review
         * board W4-R2 F2): returning it unchecked defeated every
         * caller's NULL guard and crashed on write. Translate to the
         * NULL the ownership protocol defines.
         */
        if (addr == MAP_FAILED) {
            return NULL;
        }
        return addr;
    }
}

void platform_internal_unmap(void *addr, size_t size)
{
    if (addr == NULL || size == 0u) {
        return;
    }
    (void)munmap(addr, size);
}
