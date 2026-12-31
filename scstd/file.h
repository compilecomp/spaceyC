#ifndef SCSTD_FILE_H
#define SCSTD_FILE_H

#include "base.h"

/*
 * Wave-1 scstd scope (design 4.1/4.9; plan.md M0): file.h covers the
 * required open/read/write/seek/map primitives. The design's
 * journal.h, fingerprint.h, and the sc_process_* (fork/exec/wait)
 * wrappers are DEFERRED until the incremental-compilation wave (M10.1+)
 * that consumes them; their status values SC_CORRUPT_DATA and
 * SC_STALE_CACHE are already defined in base.h per design 4.2.
 */

/* File descriptor handle with explicit ownership. */
typedef struct {
    int fd;
    bool valid;
} SC_File;

SC_Status sc_file_open(SC_File *file, SC_String path, bool readable, bool writable, bool create, bool truncate);
SC_Status sc_file_open_temp(SC_File *file, SC_String directory, SC_String prefix);
void sc_file_close(SC_File *file);
SC_Status sc_file_read(SC_File *file, void *dst, size_t size, size_t *bytes_read);
SC_Status sc_file_write(SC_File *file, const void *src, size_t size, size_t *bytes_written);
SC_Status sc_file_pread(SC_File *file, void *dst, size_t size, uint64_t offset, size_t *bytes_read);
SC_Status sc_file_pwrite(SC_File *file, const void *src, size_t size, uint64_t offset, size_t *bytes_written);
SC_Status sc_file_seek(SC_File *file, uint64_t offset);
SC_Status sc_file_truncate(SC_File *file, uint64_t size);
SC_Status sc_file_size(const SC_File *file, uint64_t *size);
SC_Status sc_file_map(SC_File *file, uint64_t offset, size_t length, bool writable, const void **mapping);
SC_Status sc_file_unmap(const void *mapping, size_t length);
SC_Status sc_file_rename(SC_String from, SC_String to);
/*
 * rename(2) over two caller-owned NUL-terminated C strings. This is
 * the zero-copy commit path for callers that already hold C strings
 * (argv operands, recovered /proc/self/fd names): no path-sized
 * conversion windows are taken (ACS 16.1 elimination; the SC_String
 * form must hold two PATH_MAX windows simultaneously).
 * Kernel-facing behavior is identical to sc_file_rename: both make
 * exactly one rename(2) call (POSIX.1-2008 removed EINTR from
 * rename; review board W3C3-R4 F1), and a failed call maps to
 * SC_IO_ERROR. NULL operands are invalid.
 */
SC_Status sc_file_rename_cstr(const char *from, const char *to);
SC_Status sc_file_unlink(SC_String path);
SC_Status sc_file_fsync(SC_File *file);
SC_Status sc_file_flush_close(SC_File *file);

size_t sc_file_page_size(void);

#endif
