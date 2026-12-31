#ifndef TESTING_PLATFORM_H
#define TESTING_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Native platform boundary (c23-compiler-testing-architecture.md
 * sections 1, 6). C23 does not standardize process creation,
 * filesystem traversal, or clocks; those services live behind this
 * interface and only testing/platform sources include host OS headers.
 * No other harness file may include POSIX or system headers.
 *
 * Wave 4 scope note (recorded in plan.md): the scheduler supervises
 * child processes through a single threaded poll loop over
 * process_spawn; no thread platform service is required, so none is
 * exposed. The architecture's dependency boundary is unchanged.
 */

/* All paths are borrowed NUL terminated C strings. */

/* Returns true when the path exists (any kind). */
bool platform_path_exists(const char *path);

/* Returns true when the path exists and is a directory. */
bool platform_is_directory(const char *path);

/* Returns the file size in bytes, or false when it cannot be stat'ed. */
bool platform_file_size(const char *path, uint64_t *size_out);

/*
 * Creates path and every missing parent. Returns true when the
 * directory exists on return. Fails when a non directory blocks the
 * path.
 */
bool platform_mkdir_recursive(const char *path);

/*
 * Deletes path and, for directories, everything below it. Returns
 * true when nothing remains at path. Missing entries count as
 * removed.
 */
bool platform_remove_tree(const char *path);

/*
 * Copies a regular file. Returns false when the source cannot be
 * read or the destination cannot be written atomically (write to a
 * temporary in the destination directory, fsync, rename).
 */
bool platform_copy_file(const char *from, const char *to);

/*
 * Writes exactly size bytes to path, atomically (temporary file in
 * the destination directory, fsync, rename). Returns false on any
 * I/O failure; a pre existing file survives a failed write.
 */
bool platform_write_file(const char *path, const void *data,
                         size_t size);

/* Appends; creates the file when missing. */
bool platform_append_file(const char *path, const void *data,
                          size_t size);

/* Reads the whole file into buffer (arena allocated). False on I/O error. */
bool platform_read_file(const char *path, char **data_out,
                        size_t *size_out);

/* Deletes one file or empty directory. Missing entries count as success. */
bool platform_unlink(const char *path);

/*
 * Raw console writers (terminal reporting; no stdio anywhere in the
 * harness). Return true when every byte was written (retrying EINTR
 * and partial writes; EPIPE returns true for stdout so a closed pipe
 * does not fail a run).
 */
bool platform_write_stdout(const char *data, size_t size);
bool platform_write_stderr(const char *data, size_t size);

/*
 * Directory listing. Calls visitor(name, is_dir, user) for each
 * entry ("." and ".." excluded) until it returns false or the list
 * ends; returns false when the directory cannot be opened. Entries
 * are visited in readdir order; callers sort when they need order.
 */
typedef bool (*PlatformDirVisitor)(const char *name, bool is_dir,
                                   void *user);
bool platform_list_directory(const char *path,
                             PlatformDirVisitor visitor, void *user);

/*
 * Joins directory and name into a heapless result: writes at most
 * capacity bytes and returns the full needed length. Returns
 * (size_t)-1 when capacity is 0. A '/' separator is inserted when
 * dir does not end with one.
 */
size_t platform_path_join(const char *dir, const char *name,
                          char *buffer, size_t capacity);

/* Monotonic milliseconds since an arbitrary fixed point. */
uint64_t platform_monotonic_ms(void);

/* Wall clock milliseconds since the Unix epoch (run ids, stamps). */
uint64_t platform_epoch_ms(void);

/*
 * Formatted timestamp "YYYYMMDD-HHMMSS" in UTC for the given epoch
 * milliseconds: 16 bytes needed (15 text plus the terminator). A
 * buffer smaller than 16 receives nothing; the needed length is
 * always returned. No stdio: integer formatting only.
 */
size_t platform_format_utc_stamp(uint64_t epoch_ms, char *buffer,
                                 size_t capacity);

/* Look-up in the harness environment; NULL when absent. */
const char *platform_getenv(const char *name);

/* Process id of the harness itself (metadata records). */
uint64_t platform_process_id(void);

#endif
