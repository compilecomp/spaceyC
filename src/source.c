#include "source.h"

#include <stddef.h>

#include "scstd/arena.h"
#include "scstd/file.h"
#include "scstd/memory.h"

/*
 * Source manager (design sections 2.2 and 3.2). Every mapping has an
 * explicit lifetime; the manager is the single owner of file identity,
 * size, and mapping state. No stdio, no per-file heap allocation:
 * path storage lives in one fixed arena owned by the manager.
 *
 * Wave 1 operational bound: the file table is a fixed-capacity array
 * of SC_SOURCE_MAX_FILE_COUNT entries (256). Registering more files
 * returns SC_LIMIT_EXCEEDED. This is a resource guard only; no
 * semantics are silently truncated by it. The bound is raised in a
 * later wave by making the table an arena-grown structure.
 */

#define SC_SOURCE_MAX_FILE_COUNT 256u
#define SC_SOURCE_MAX_PATH_BYTES 4096u

typedef struct {
    char path[SC_SOURCE_MAX_PATH_BYTES];
    size_t path_length;
    uint64_t size;
    const void *mapping;
    bool registered;
    bool mapped;
} SC_SourceFile;

struct SC_SourceManager {
    SC_SourceFile files[SC_SOURCE_MAX_FILE_COUNT];
    size_t file_count;
    /*
     * Wave-2 locate cache: single-entry, monotonic forward resume
     * state for sc_source_locate (see the comment inside that
     * function for the full design record). Plain struct members, no
     * allocation, O(1) state for one file. cached_file_id 0 means
     * "no cached state"; real file IDs are 1..file_count.
     */
    uint64_t cached_offset;         /* resume position within that file */
    uint64_t cached_newline_count;  /* newlines in [0, cached_offset) */
    uint64_t cached_newline_end;    /* byte after the last of them */
    uint32_t cached_file_id;        /* 0 = empty cache */
    SC_Arena path_arena;
};

/*
 * The manager object is a fixed-capacity static instance: no heap
 * allocation, no per-file allocation. Path storage lives in the
 * fixed per-file path arrays; the path arena is initialized for
 * later-wave growth and stays empty in wave 2 (the per-file fixed
 * path arrays remain the storage). The instance is not
 * reentrant; the compiler pipeline uses exactly one source manager
 * at a time (design section 3.2 single-owner rule).
 */
static SC_SourceManager sc_source_manager_instance;
static bool sc_source_manager_live;

/* Empties the locate cache (see struct SC_SourceManager). */
static void sc_source_locate_cache_reset(SC_SourceManager *mgr)
{
    mgr->cached_file_id = 0u;
    mgr->cached_offset = 0u;
    mgr->cached_newline_count = 0u;
    mgr->cached_newline_end = 0u;
}

SC_SourceManager *sc_source_create(void)
{
    if (sc_source_manager_live) {
        return &sc_source_manager_instance;
    }
    sc_source_manager_instance.file_count = 0u;
    /* Explicit cache reset: static storage is zero-initialized and
     * sc_source_destroy resets too, but owning the empty-cache
     * invariant in create/destroy keeps it local and verifiable. */
    sc_source_locate_cache_reset(&sc_source_manager_instance);
    if (sc_arena_init(&sc_source_manager_instance.path_arena, 0u, 0u) !=
        SC_OK) {
        return NULL;
    }
    sc_source_manager_live = true;
    return &sc_source_manager_instance;
}

static SC_SourceFile *sc_source_file(SC_SourceManager *mgr, uint32_t file_id)
{
    if (mgr == NULL || file_id == 0u ||
        (size_t)file_id > mgr->file_count) {
        return NULL;
    }
    SC_SourceFile *file = &mgr->files[file_id - 1u];
    return file->registered ? file : NULL;
}

static void sc_source_unmap_file(SC_SourceFile *file)
{
    if (file->mapped) {
        (void)sc_file_unmap(file->mapping, (size_t)file->size);
        file->mapping = NULL;
        file->mapped = false;
    }
}

void sc_source_destroy(SC_SourceManager *mgr)
{
    if (mgr == NULL || !sc_source_manager_live) {
        return;
    }
    for (size_t i = 0u; i < mgr->file_count; ++i) {
        SC_SourceFile *file = &mgr->files[i];
        if (file->registered) {
            sc_source_unmap_file(file);
        }
    }
    sc_arena_destroy(&mgr->path_arena);
    sc_memset(mgr->files, 0, sizeof(mgr->files));
    mgr->file_count = 0u;
    /* The locate cache is reset with the manager: a new create() call
     * must never inherit newline state across manager lifetimes. */
    sc_source_locate_cache_reset(mgr);
    sc_source_manager_live = false;
}

/* Rebuilds the SC_String view of the stored path for internal calls. */
static SC_String sc_source_file_path(const SC_SourceFile *file)
{
    SC_String path;
    path.data = file->path;
    path.length = file->path_length;
    return path;
}

SC_Status sc_source_register(SC_SourceManager *mgr, SC_String path,
                             uint32_t *file_id)
{
    if (mgr == NULL || file_id == NULL || path.data == NULL ||
        path.length == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (mgr->file_count >= SC_SOURCE_MAX_FILE_COUNT) {
        return SC_LIMIT_EXCEEDED;
    }
    if (path.length > SC_SOURCE_MAX_PATH_BYTES) {
        return SC_LIMIT_EXCEEDED;
    }

    /*
     * Open the file read-only only to record its current size, then
     * close immediately. The mapping itself is taken later by
     * sc_source_map, so register never holds an fd.
     */
    SC_File handle;
    if (sc_file_open(&handle, path, true, false, false, false) != SC_OK) {
        return SC_IO_ERROR;
    }
    uint64_t size = 0u;
    SC_Status status = sc_file_size(&handle, &size);
    sc_file_close(&handle);
    if (status != SC_OK) {
        return status;
    }

    /*
     * Path identity (review R1 finding 9): re-registering the same
     * path returns the EXISTING stable id instead of consuming
     * another table slot. Repeated #include of one header is the
     * normal case; without the dedup the fixed 256-entry table
     * would bound include operations, not distinct files. The first
     * registration's recorded size stays authoritative for the
     * translation unit (id stability beats re-stat).
     */
    {
        size_t i;
        for (i = 0u; i < mgr->file_count; ++i) {
            if (mgr->files[i].registered &&
                mgr->files[i].path_length == path.length &&
                sc_memcmp(mgr->files[i].path, path.data, path.length) == 0) {
                *file_id = (uint32_t)(i + 1u);
                return SC_OK;
            }
        }
    }

    size_t index = mgr->file_count;
    SC_SourceFile *file = &mgr->files[index];
    sc_memset(file, 0, sizeof(*file));
    sc_memcpy(file->path, path.data, path.length);
    file->path_length = path.length;
    file->size = size;
    file->mapping = NULL;
    file->mapped = false;
    file->registered = true;
    mgr->file_count = index + 1u;
    *file_id = (uint32_t)(index + 1u);
    return SC_OK;
}

SC_Status sc_source_map(SC_SourceManager *mgr, uint32_t file_id,
                        SC_Bytes *contents)
{
    SC_SourceFile *file = sc_source_file(mgr, file_id);
    if (file == NULL || contents == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    /* Map while already mapped: reuse the live mapping (documented). */
    if (file->mapped) {
        contents->data = (const char *)file->mapping;
        contents->length = (size_t)file->size;
        return SC_OK;
    }

    SC_File handle;
    if (sc_file_open(&handle, sc_source_file_path(file), true, false,
                     false, false) != SC_OK) {
        return SC_IO_ERROR;
    }
    const void *mapping = NULL;
    SC_Status status = sc_file_map(&handle, 0u, (size_t)file->size, false,
                                   &mapping);
    sc_file_close(&handle);
    if (status != SC_OK) {
        return status;
    }

    file->mapping = mapping;
    file->mapped = true;
    contents->data = (const char *)mapping;
    contents->length = (size_t)file->size;
    return SC_OK;
}

void sc_source_unmap(SC_SourceManager *mgr, uint32_t file_id)
{
    SC_SourceFile *file = sc_source_file(mgr, file_id);
    if (file != NULL) {
        sc_source_unmap_file(file);
        if (mgr->cached_file_id == file_id) {
            /* The cached newline state was computed against a mapping
             * that is now gone; a later remap may present different
             * bytes, so the cache entry dies with the mapping. */
            sc_source_locate_cache_reset(mgr);
        }
    }
}

SC_Status sc_source_locate(const SC_SourceManager *mgr, uint32_t file_id,
                           uint64_t offset, uint32_t *line,
                           uint32_t *column)
{
    if (mgr == NULL || file_id == 0u ||
        (size_t)file_id > mgr->file_count ||
        !mgr->files[file_id - 1u].registered) {
        return SC_INVALID_ARGUMENT;
    }
    const SC_SourceFile *file = &mgr->files[file_id - 1u];
    if (line == NULL || column == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (offset > file->size) {
        return SC_OVERFLOW;
    }
    if (!file->mapped) {
        return SC_INVALID_ARGUMENT;
    }

    /*
     * Wave-2 line lookup (honest decision record; supersedes the
     * wave-1 "newline index at map time" promise).
     *
     * REJECTED: a full per-file newline index built at map time. It
     * is input-proportional RAM (one entry per source line), which
     * the design forbids (design section 0 constraints 5 and 6:
     * working state stays proportional to retained information;
     * design section 15 resource policy; ACS section 16.1 requires
     * eliminating storage before building any index, and ACS section
     * 48 rejects a cache whose storage exceeds the cost of
     * recomputation). Diagnostics are rare, so the diagnostic path
     * accepts a bounded byte scan over the live mapping instead.
     *
     * IMPLEMENTED: a SINGLE-ENTRY monotonic forward resume cache in
     * the manager: four plain struct members (O(1) state), one file
     * at a time, no allocation. When a locate call arrives for the
     * cached file with offset >= cached_offset, the newline count
     * resumes from the cached position instead of rescanning from
     * byte 0; any other query (different file, or backward offset)
     * scans from the start and refreshes the cache. The cache is
     * invalidated on unmap of the cached file, and reset in create
     * and destroy; within one mapping lifetime the manager assumes
     * its input mapping does not change (single-owner input, the
     * same assumption every (file_id, offset, length) token makes).
     *
     * A refresh is stored only at a clean boundary position: an
     * offset that would split a \r\n pair (\r at offset-1, \n at
     * offset) is NOT cached. At such an offset the scan consumed the
     * \r as a lone newline (the pair check tests i + 1 < offset),
     * while any forward query would consume \r\n as one newline;
     * caching it would change observable line numbers. Skipping the
     * refresh costs one byte of resume progress and preserves exact
     * wave-1 semantics.
     *
     * Newline normalization matches the lexer unchanged: \n, \r\n,
     * and lone \r each end one line. The column counts bytes after
     * the last newline (byte offset, not character count), 1-based.
     */
    const unsigned char *bytes = (const unsigned char *)file->mapping;
    const bool cache_owner = (mgr == &sc_source_manager_instance);
    uint64_t newline_count = 0u;
    uint64_t last_newline_end = 0u;
    uint64_t i = 0u;

    if (cache_owner &&
        sc_source_manager_instance.cached_file_id == file_id &&
        offset >= sc_source_manager_instance.cached_offset) {
        i = sc_source_manager_instance.cached_offset;
        newline_count = sc_source_manager_instance.cached_newline_count;
        last_newline_end = sc_source_manager_instance.cached_newline_end;
    }

    while (i < offset) {
        if (bytes[i] == (unsigned char)'\r') {
            ++newline_count;
            i += (i + 1u < offset && bytes[i + 1u] == (unsigned char)'\n')
                     ? 2u
                     : 1u;
            last_newline_end = i;
            continue;
        }
        if (bytes[i] == (unsigned char)'\n') {
            ++newline_count;
            ++i;
            last_newline_end = i;
            continue;
        }
        ++i;
    }
    *line = (uint32_t)(newline_count + 1u);
    *column = (uint32_t)(offset - last_newline_end + 1u);

    /* Refresh only at clean boundary positions (see comment above).
     * The singleton check keeps the const manager contract honest:
     * only the one real instance owns cache state. */
    if (cache_owner &&
        !(offset >= 1u && offset < file->size &&
          bytes[offset - 1u] == (unsigned char)'\r' &&
          bytes[offset] == (unsigned char)'\n')) {
        sc_source_manager_instance.cached_file_id = file_id;
        sc_source_manager_instance.cached_offset = offset;
        sc_source_manager_instance.cached_newline_count = newline_count;
        sc_source_manager_instance.cached_newline_end = last_newline_end;
    }
    return SC_OK;
}

size_t sc_source_file_count(const SC_SourceManager *mgr)
{
    return (mgr != NULL && sc_source_manager_live) ? mgr->file_count : 0u;
}
