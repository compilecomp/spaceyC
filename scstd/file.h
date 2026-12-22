#ifndef SCSTD_FILE_H
#define SCSTD_FILE_H

#include "base.h"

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
SC_Status sc_file_unlink(SC_String path);
SC_Status sc_file_fsync(SC_File *file);
SC_Status sc_file_flush_close(SC_File *file);

size_t sc_file_page_size(void);

#endif
