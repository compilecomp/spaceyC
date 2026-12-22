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
    SC_Arena path_arena;
};

/*
 * The manager object is a fixed-capacity static instance: no heap
 * allocation, no per-file allocation. Path storage lives in the
 * fixed per-file path arrays; the path arena is initialized for
 * later-wave growth and stays empty in wave 1. The instance is not
 * reentrant; the compiler pipeline uses exactly one source manager
 * at a time (design section 3.2 single-owner rule).
 */
static SC_SourceManager sc_source_manager_instance;
static bool sc_source_manager_live;

SC_SourceManager *sc_source_create(void)
{
    if (sc_source_manager_live) {
        return &sc_source_manager_instance;
    }
    sc_source_manager_instance.file_count = 0u;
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
     * Wave 1 line lookup counts newlines in the mapping up to the
     * offset on every call: O(length) per locate. The design requires
     * that line lookup not repeatedly rescan for the diagnostic path;
     * wave 1 accepts the rescan because diagnostics are rare relative
     * to scanning, and the lexer itself never calls locate (it emits
     * (file_id, 0, 0) locations). Wave 2 replaces this with a
     * per-file newline index built once at map time.
     *
     * Newline normalization matches the lexer: \n, \r\n, and lone \r
     * each end one line. The column counts bytes after the last
     * newline (byte offset, not character count), 1-based.
     */
    const unsigned char *bytes = (const unsigned char *)file->mapping;
    uint64_t newline_count = 0u;
    uint64_t last_newline_end = 0u;
    uint64_t i = 0u;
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
    return SC_OK;
}

size_t sc_source_file_count(const SC_SourceManager *mgr)
{
    return (mgr != NULL && sc_source_manager_live) ? mgr->file_count : 0u;
}
