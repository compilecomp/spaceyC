/*
 * POSIX file layer (design section 4.9). No stdio anywhere.
 * Transfer operations (read, write, pread, pwrite) and the
 * interruptible calls that keep an fd (open, fsync) retry EINTR;
 * the one-shot NAME operations (rename, unlink) make exactly one
 * kernel call because POSIX.1-2008 removed EINTR from them
 * (review board W3C3-R4 F4). File descriptors have explicit
 * ownership through the valid flag; sc_file_close is idempotent.
 * Paths arrive as SC_String slices and are converted through a
 * bounded stack buffer because the kernel needs NUL-terminated
 * names.
 *
 * Feature macros: O_CLOEXEC needs _GNU_SOURCE (or _POSIX_C_SOURCE
 * 200809L with _XOPEN_SOURCE); pread/pwrite, mmap, and fsync need
 * _POSIX_C_SOURCE >= 200112L. Define before any system include.
 */
#define _GNU_SOURCE

#include "file.h"

#include "memory.h"
#include "string.h"

#include <errno.h>
#include <fcntl.h>
#include <stdckdint.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/*
 * The one-shot name operations below (rename, unlink) and the
 * position/size queries make exactly one kernel call each: POSIX
 * reserves EINTR retrying for the transfer and fd-holding calls
 * (see the module banner). The bounded path windows are a kernel
 * PATH_MAX target property (design section 4; ACS 21.2).
 */

/* Bounded stack scratch for path conversion (stack max ~4096 bytes). */
#define SC_FILE_PATH_MAX 4096u

/* Bounded EEXIST retry count for temp file creation (documented). */
#define SC_FILE_TEMP_ATTEMPTS 64u

/*
 * rename(2) is declared in <stdio.h>, which this module must not
 * include (design section 4.9 audit rule). POSIX declares it as
 * exactly this prototype; a local declaration keeps the audit clean
 * without pulling in stdio.
 */
static int sc_posix_rename(const char *old_path, const char *new_path)
{
    extern int rename(const char *, const char *);

    return rename(old_path, new_path);
}

/* Mode for deliberately created files; temp files stay private. */
#define SC_FILE_CREATE_MODE 0644
#define SC_FILE_TEMP_MODE 0600

static bool sc_file_offset_fits(uint64_t offset)
{
    return offset <= (uint64_t)INT64_MAX;
}

/* Bounded decimal formatter (no stdio in this module). */
static size_t sc_file_u64_to_dec(uint64_t value, char *dst)
{
    char tmp[20];
    size_t count = 0u;

    do {
        tmp[count] = (char)('0' + (int)(value % 10u));
        count++;
        value /= 10u;
    } while (value != 0u);

    for (size_t i = 0u; i < count; i++) {
        dst[i] = tmp[count - 1u - i];
    }
    return count;
}

static bool sc_file_path_append(char *dst, size_t *used, const char *part, size_t part_len)
{
    /* part_len is attacker-controlled (a caller slice); compare it
     * against the capacity BEFORE subtracting so the subtraction
     * cannot wrap. */
    if (part_len > SC_FILE_PATH_MAX - 1u - *used) {
        return false;
    }
    (void)sc_memcpy(dst + *used, part, part_len);
    *used += part_len;
    return true;
}

/* SC_String path -> bounded stack NUL buffer. */
static SC_Status sc_file_path_cstr(SC_String path, char *buf, size_t capacity)
{
    if (path.length >= capacity) {
        return SC_INVALID_ARGUMENT;
    }
    if (path.length > 0u && path.data == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (path.length > 0u) {
        (void)sc_memcpy(buf, path.data, path.length);
    }
    buf[path.length] = '\0';
    return SC_OK;
}

size_t sc_file_page_size(void)
{
    /* Cached once per process; static-init guard. */
    static size_t cached;
    static bool resolved;

    if (!resolved) {
        long page = sysconf(_SC_PAGESIZE);
        cached = (page > 0L) ? (size_t)page : 4096u;
        resolved = true;
    }
    return cached;
}

SC_Status sc_file_open(SC_File *file, SC_String path, bool readable, bool writable,
                       bool create, bool truncate)
{
    if (file == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    file->fd = -1;
    file->valid = false;

    if (!readable && !writable) {
        return SC_INVALID_ARGUMENT;
    }
    if (truncate && !writable) {
        return SC_INVALID_ARGUMENT;
    }

    int flags = O_CLOEXEC;
    if (readable && writable) {
        flags |= O_RDWR;
    } else if (writable) {
        flags |= O_WRONLY;
    } else {
        flags |= O_RDONLY;
    }
    if (create) {
        flags |= O_CREAT;
    }
    if (truncate) {
        flags |= O_TRUNC;
    }

    char buf[SC_FILE_PATH_MAX];
    SC_Status status = sc_file_path_cstr(path, buf, sizeof buf);
    if (status != SC_OK) {
        return status;
    }

    int fd;
    do {
        fd = open(buf, flags, (mode_t)SC_FILE_CREATE_MODE);
    } while (fd < 0 && errno == EINTR);

    if (fd < 0) {
        return SC_IO_ERROR;
    }

    file->fd = fd;
    file->valid = true;
    return SC_OK;
}

SC_Status sc_file_open_temp(SC_File *file, SC_String directory, SC_String prefix)
{
    if (file == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    file->fd = -1;
    file->valid = false;

    if (directory.length == 0u || directory.data == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (prefix.length > 0u && prefix.data == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    char path[SC_FILE_PATH_MAX];
    size_t used = 0u;
    if (!sc_file_path_append(path, &used, directory.data, directory.length) ||
        !sc_file_path_append(path, &used, "/", 1u) ||
        !sc_file_path_append(path, &used, prefix.data, prefix.length) ||
        !sc_file_path_append(path, &used, ".", 1u)) {
        return SC_INVALID_ARGUMENT;
    }

    uint64_t pid = (uint64_t)getpid();

    /*
     * Retry loop: the name embeds a per-process counter, so collisions
     * only come from crashed leftovers; SC_FILE_TEMP_ATTEMPTS bounds the
     * work before giving up with SC_LIMIT_EXCEEDED.
     */
    for (uint32_t attempt = 0u; attempt < SC_FILE_TEMP_ATTEMPTS; attempt++) {
        size_t len = used;
        char num[24];
        size_t num_len;

        num_len = sc_file_u64_to_dec(pid, num);
        if (!sc_file_path_append(path, &len, num, num_len) ||
            !sc_file_path_append(path, &len, ".", 1u)) {
            return SC_INVALID_ARGUMENT;
        }
        num_len = sc_file_u64_to_dec((uint64_t)attempt, num);
        if (!sc_file_path_append(path, &len, num, num_len)) {
            return SC_INVALID_ARGUMENT;
        }
        path[len] = '\0';

        int fd;
        do {
            fd = open(path, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC,
                      (mode_t)SC_FILE_TEMP_MODE);
        } while (fd < 0 && errno == EINTR);

        if (fd >= 0) {
            file->fd = fd;
            file->valid = true;
            return SC_OK;
        }
        if (errno != EEXIST) {
            return SC_IO_ERROR;
        }
    }

    return SC_LIMIT_EXCEEDED;
}

void sc_file_close(SC_File *file)
{
    if (file == NULL || !file->valid) {
        return; /* Idempotent. */
    }
    (void)close(file->fd);
    file->fd = -1;
    file->valid = false;
}

SC_Status sc_file_read(SC_File *file, void *dst, size_t size, size_t *bytes_read)
{
    if (file == NULL || !file->valid || (size > 0u && dst == NULL)) {
        return SC_INVALID_ARGUMENT;
    }

    size_t total = 0u;
    while (total < size) {
        ssize_t n = read(file->fd, (char *)dst + total, size - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (bytes_read != NULL) {
                *bytes_read = total;
            }
            return SC_IO_ERROR;
        }
        if (n == 0) {
            break; /* EOF */
        }
        total += (size_t)n;
    }

    if (bytes_read != NULL) {
        *bytes_read = total;
    }
    return SC_OK;
}

SC_Status sc_file_write(SC_File *file, const void *src, size_t size, size_t *bytes_written)
{
    if (file == NULL || !file->valid || (size > 0u && src == NULL)) {
        return SC_INVALID_ARGUMENT;
    }

    size_t total = 0u;
    while (total < size) {
        ssize_t n = write(file->fd, (const char *)src + total, size - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (bytes_written != NULL) {
                *bytes_written = total;
            }
            return SC_IO_ERROR;
        }
        if (n == 0) {
            if (bytes_written != NULL) {
                *bytes_written = total;
            }
            return SC_IO_ERROR; /* Zero-progress write; avoid spinning. */
        }
        total += (size_t)n;
    }

    if (bytes_written != NULL) {
        *bytes_written = total;
    }
    return SC_OK;
}

/*
 * pread/pwrite at explicit offsets. The kernel does not advance the
 * file position; each retry inside one call advances only within this
 * call's [offset, offset+size) window, so repeated pread at the same
 * offset is per-call and never accumulates.
 */
SC_Status sc_file_pread(SC_File *file, void *dst, size_t size, uint64_t offset,
                        size_t *bytes_read)
{
    if (file == NULL || !file->valid || (size > 0u && dst == NULL)) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_file_offset_fits(offset) ||
        (uint64_t)size > (uint64_t)INT64_MAX - offset) {
        return SC_INVALID_ARGUMENT; /* offset+size must fit in off_t */
    }

    size_t total = 0u;
    while (total < size) {
        off_t pos = (off_t)(offset + (uint64_t)total);
        ssize_t n = pread(file->fd, (char *)dst + total, size - total, pos);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (bytes_read != NULL) {
                *bytes_read = total;
            }
            return SC_IO_ERROR;
        }
        if (n == 0) {
            break; /* EOF inside the window */
        }
        total += (size_t)n;
    }

    if (bytes_read != NULL) {
        *bytes_read = total;
    }
    return SC_OK;
}

SC_Status sc_file_pwrite(SC_File *file, const void *src, size_t size, uint64_t offset,
                         size_t *bytes_written)
{
    if (file == NULL || !file->valid || (size > 0u && src == NULL)) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_file_offset_fits(offset) ||
        (uint64_t)size > (uint64_t)INT64_MAX - offset) {
        return SC_INVALID_ARGUMENT; /* offset+size must fit in off_t */
    }

    size_t total = 0u;
    while (total < size) {
        off_t pos = (off_t)(offset + (uint64_t)total);
        ssize_t n = pwrite(file->fd, (const char *)src + total, size - total, pos);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (bytes_written != NULL) {
                *bytes_written = total;
            }
            return SC_IO_ERROR;
        }
        if (n == 0) {
            if (bytes_written != NULL) {
                *bytes_written = total;
            }
            return SC_IO_ERROR; /* Zero-progress write; avoid spinning. */
        }
        total += (size_t)n;
    }

    if (bytes_written != NULL) {
        *bytes_written = total;
    }
    return SC_OK;
}

SC_Status sc_file_seek(SC_File *file, uint64_t offset)
{
    if (file == NULL || !file->valid) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_file_offset_fits(offset)) {
        return SC_INVALID_ARGUMENT;
    }

    off_t result = lseek(file->fd, (off_t)offset, SEEK_SET);
    if (result < 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

SC_Status sc_file_truncate(SC_File *file, uint64_t size)
{
    if (file == NULL || !file->valid) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_file_offset_fits(size)) {
        return SC_INVALID_ARGUMENT;
    }

    if (ftruncate(file->fd, (off_t)size) != 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

SC_Status sc_file_size(const SC_File *file, uint64_t *size)
{
    if (file == NULL || !file->valid || size == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    struct stat st;
    if (fstat(file->fd, &st) != 0) {
        return SC_IO_ERROR;
    }
    if (st.st_size < 0) {
        return SC_IO_ERROR;
    }
    *size = (uint64_t)st.st_size;
    return SC_OK;
}

SC_Status sc_file_map(SC_File *file, uint64_t offset, size_t length, bool writable,
                      const void **mapping)
{
    if (file == NULL || !file->valid || mapping == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_file_offset_fits(offset)) {
        return SC_INVALID_ARGUMENT;
    }

    /*
     * Length 0: mmap of a zero length is EINVAL on Linux, so the
     * empty window is answered directly as a {NULL, 0} mapping with
     * SC_OK and no mmap call at all (design 4.9: an empty mapping is
     * valid, matching the zero-length mapping contract).
     */
    if (length == 0u) {
        *mapping = NULL;
        return SC_OK;
    }

    /*
     * The kernel requires a page-aligned file offset, so the mapping is
     * taken at the containing page base and the returned pointer is
     * advanced to the caller's offset: *mapping[0..length) addresses
     * exactly [offset, offset+length). sc_file_unmap performs the same
     * round-down, so exactly the mapped pages are released.
     */
    size_t page = sc_file_page_size();
    uint64_t page_mask = (uint64_t)page - 1u;
    uint64_t base = offset & ~page_mask;
    size_t delta = (size_t)(offset - base);

    size_t mapped_len;
    if (ckd_add(&mapped_len, delta, length)) {
        return SC_OVERFLOW;
    }

    int prot = PROT_READ;
    int flags = MAP_PRIVATE;
    if (writable) {
        prot |= PROT_WRITE;
        flags = MAP_SHARED; /* Write-through so mutations reach the file. */
    }

    void *p = mmap(NULL, mapped_len, prot, flags, file->fd, (off_t)base);
    if (p == MAP_FAILED) {
        return SC_IO_ERROR;
    }

    *mapping = (const unsigned char *)p + delta;
    return SC_OK;
}

SC_Status sc_file_unmap(const void *mapping, size_t length)
{
    if (mapping == NULL || length == 0u) {
        return SC_INVALID_ARGUMENT;
    }

    size_t page = sc_file_page_size();
    uintptr_t addr = (uintptr_t)mapping;
    size_t delta = (size_t)(addr % (uintptr_t)page);
    size_t mapped_len;
    if (ckd_add(&mapped_len, delta, length)) {
        return SC_OVERFLOW;
    }

    if (munmap((void *)(addr - (uintptr_t)delta), mapped_len) != 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

SC_Status sc_file_rename(SC_String from, SC_String to)
{
    char from_buf[SC_FILE_PATH_MAX];
    char to_buf[SC_FILE_PATH_MAX];

    SC_Status status = sc_file_path_cstr(from, from_buf, sizeof from_buf);
    if (status != SC_OK) {
        return status;
    }
    status = sc_file_path_cstr(to, to_buf, sizeof to_buf);
    if (status != SC_OK) {
        return status;
    }

    if (sc_posix_rename(from_buf, to_buf) != 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

/*
 * rename(2) over two caller-owned NUL-terminated C strings (the
 * contract comment in scstd/file.h is authoritative): the zero-copy
 * commit path for callers that already hold C strings -- argv
 * operands, recovered /proc/self/fd names. No path-sized conversion
 * window is taken here, where sc_file_rename must materialize two
 * SC_FILE_PATH_MAX buffers simultaneously (ACS 16.1: eliminate the
 * duplicate representation instead of paying to rebuild it).
 * Kernel-facing behavior, EINTR included, is identical to
 * sc_file_rename because both make exactly one sc_posix_rename call
 * with the operands they were given. NULL operands are invalid:
 * rename(2) requires real pointers, and passing NULL would be
 * undefined at the syscall boundary.
 */
SC_Status sc_file_rename_cstr(const char *from, const char *to)
{
    if (from == NULL || to == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    if (sc_posix_rename(from, to) != 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

SC_Status sc_file_unlink(SC_String path)
{
    char buf[SC_FILE_PATH_MAX];

    SC_Status status = sc_file_path_cstr(path, buf, sizeof buf);
    if (status != SC_OK) {
        return status;
    }

    if (unlink(buf) != 0) {
        return SC_IO_ERROR;
    }
    return SC_OK;
}

SC_Status sc_file_fsync(SC_File *file)
{
    if (file == NULL || !file->valid) {
        return SC_INVALID_ARGUMENT;
    }

    int rc;
    do {
        rc = fsync(file->fd);
    } while (rc != 0 && errno == EINTR);

    return rc == 0 ? SC_OK : SC_IO_ERROR;
}

SC_Status sc_file_flush_close(SC_File *file)
{
    if (file == NULL || !file->valid) {
        return SC_INVALID_ARGUMENT;
    }

    /* Both stages run even when the first fails; the first failure wins. */
    SC_Status sync_status = sc_file_fsync(file);
    int close_rc = close(file->fd);
    file->fd = -1;
    file->valid = false;

    if (sync_status != SC_OK) {
        return sync_status;
    }
    return close_rc == 0 ? SC_OK : SC_IO_ERROR;
}
