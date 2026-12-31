#ifndef SPACEYC_SOURCE_H
#define SPACEYC_SOURCE_H

#include "scstd/base.h"

/*
 * Source manager: file identity, mapping, and line/column lookup
 * (design sections 2.2 and 3.2). Every mapping has an explicit
 * lifetime; the manager is the single owner.
 */
typedef struct SC_SourceManager SC_SourceManager;

SC_SourceManager *sc_source_create(void);
void sc_source_destroy(SC_SourceManager *mgr);

/*
 * Registers a file by path and returns its stable file ID.
 * Registering an already registered path returns the existing id
 * (path identity: one record per distinct path). The file is opened
 * and its size recorded; the mapping itself is taken at read time.
 *
 * Storage contract (wave 3 memory checkpoint): the file table is
 * an arena-grown append-only record array with no fixed capacity,
 * and path bytes are copied into a manager-owned arena with no
 * byte-length ceiling. The register limit is the OS layer: a path
 * the kernel cannot accept (longer than the scstd file layer's
 * PATH_MAX window) fails with SC_IO_ERROR at the size probe, and
 * an unreachable or unopenable path fails the same way. Resource
 * exhaustion fails with SC_OUT_OF_MEMORY, and the unreachable
 * uint32 file ID space overflow fails loudly with
 * SC_LIMIT_EXCEEDED; no distinct-file count or path length is
 * silently truncated.
 */
SC_Status sc_source_register(SC_SourceManager *mgr, SC_String path, uint32_t *file_id);

/*
 * Maps the file for reading and returns its complete contents as
 * a byte slice valid until sc_source_unmap is called for the same
 * file ID. Zero-length files yield a valid pointer-or-NULL mapping
 * with length 0.
 */
SC_Status sc_source_map(SC_SourceManager *mgr, uint32_t file_id, SC_Bytes *contents);

void sc_source_unmap(SC_SourceManager *mgr, uint32_t file_id);

/*
 * Computes 1-based line and column for a byte offset within a
 * mapped file. Column counts bytes after the last newline; it is
 * a byte offset, not a character count. The manager keeps a one
 * entry forward line cache; locate may refresh it (the const
 * parameter promises no observable state change through the
 * public API).
 */
SC_Status sc_source_locate(const SC_SourceManager *mgr, uint32_t file_id, uint64_t offset, uint32_t *line, uint32_t *column);

size_t sc_source_file_count(const SC_SourceManager *mgr);

#endif
