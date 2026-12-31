#include "source.h"

#include <stddef.h>

#include "scstd/arena.h"
#include "scstd/file.h"
#include "scstd/memory.h"

/*
 * Source manager (design sections 2.2 and 3.2). Every mapping has an
 * explicit lifetime; the manager is the single owner of file identity,
 * size, and mapping state. No stdio, no per-file heap allocation:
 * file records and path bytes live in two arenas owned by the manager.
 *
 * Wave 3 storage (design section 4.4 arena ownership rules; the
 * storage map section 4 source manager row promised this change):
 * the wave 1 fixed file table (256 records of inline path[4096],
 * about 1.0 MiB of static storage) is replaced by arena growth. The
 * static instance is now a few hundred bytes and storage is
 * proportional to the distinct registered paths: records grow by
 * doubling in one arena, path bytes are copied once into a second
 * arena. No storage capacity or path length bound exists in the
 * manager; the OS layer is the limit (the header wave 3 memory
 * checkpoint contract): an unopenable or kernel-unacceptable path
 * fails the register size probe with SC_IO_ERROR, and resource
 * exhaustion fails with SC_OUT_OF_MEMORY. The one count bound is
 * the structural uint32 file ID space (SC_SOURCE_ID_SPACE_MAX
 * below), which fails loudly with SC_LIMIT_EXCEEDED and is
 * unreachable before memory exhaustion. Nothing is silently
 * truncated.
 */

/* First record capacity; growth doubles (see sc_source_register). */
#define SC_SOURCE_INITIAL_RECORDS 16u

/*
 * Not a storage capacity: the public API hands out uint32_t file IDs
 * with 0 reserved as "no file", so the ID space itself ends at
 * UINT32_MAX distinct files. When the space is exhausted, register
 * reports SC_LIMIT_EXCEEDED (the documented capacity-overflow path,
 * the same policy as the interner entry ID space) instead of
 * silently wrapping a new ID to 0. The bound is unreachable in
 * practice: the record array alone costs sizeof(SC_SourceFile) bytes
 * per distinct path, so memory exhaustion fails first and
 * SC_OUT_OF_MEMORY stays the effective limit.
 */
#define SC_SOURCE_ID_SPACE_MAX ((size_t)UINT32_MAX)

typedef struct {
    SC_String path;       /* view into the manager path arena */
    uint64_t size;        /* size recorded at registration time */
    const void *mapping;  /* live mapping, or NULL while unmapped */
    bool mapped;          /* true while the mapping is held */
} SC_SourceFile;

struct SC_SourceManager {
    SC_Arena records_arena; /* record arrays; dead arrays from
                               doubling remain until destroy */
    SC_SourceFile *records; /* append-only; file IDs are index+1 */
    size_t capacity;        /* allocated slots behind records */
    size_t file_count;      /* live records; IDs are 1..file_count */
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
    SC_Arena path_arena;            /* one copy of each distinct path */
};

/*
 * The manager object is a static instance holding the two arenas by
 * value plus O(1) bookkeeping: a few hundred bytes, no fixed arrays,
 * no per-file heap object. The instance is not reentrant; the
 * compiler pipeline uses exactly one source manager at a time
 * (design section 3.2 single-owner rule).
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
    sc_source_manager_instance.capacity = 0u;
    sc_source_manager_instance.records = NULL;
    /* Explicit cache reset: static storage is zero-initialized and
     * sc_source_destroy resets too, but owning the empty-cache
     * invariant in create/destroy keeps it local and verifiable. */
    sc_source_locate_cache_reset(&sc_source_manager_instance);
    if (sc_arena_init(&sc_source_manager_instance.records_arena, 0u, 0u) !=
        SC_OK) {
        return NULL;
    }
    if (sc_arena_init(&sc_source_manager_instance.path_arena, 0u, 0u) !=
        SC_OK) {
        /* A half-initialized manager must not keep the first arena's
         * mapping alive across a retried create: destroy the live
         * arena so the failed create owns no storage. */
        sc_arena_destroy(&sc_source_manager_instance.records_arena);
        return NULL;
    }
    sc_source_manager_live = true;
    return &sc_source_manager_instance;
}

/*
 * Resolves a file ID to its record. IDs are 1..file_count and
 * records are append-only (a record exists exactly while it is
 * registered), so the count bound is the complete validity check;
 * there is no per-record registered flag since wave 3.
 */
static SC_SourceFile *sc_source_file(SC_SourceManager *mgr, uint32_t file_id)
{
    if (mgr == NULL || file_id == 0u ||
        (size_t)file_id > mgr->file_count) {
        return NULL;
    }
    return &mgr->records[file_id - 1u];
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
        sc_source_unmap_file(&mgr->records[i]);
    }
    sc_arena_destroy(&mgr->path_arena);
    sc_arena_destroy(&mgr->records_arena);
    mgr->records = NULL;
    mgr->capacity = 0u;
    mgr->file_count = 0u;
    /* The locate cache is reset with the manager: a new create() call
     * must never inherit newline state across manager lifetimes. */
    sc_source_locate_cache_reset(mgr);
    sc_source_manager_live = false;
}

SC_Status sc_source_register(SC_SourceManager *mgr, SC_String path,
                             uint32_t *file_id)
{
    if (mgr == NULL || !sc_source_manager_live || file_id == NULL ||
        path.data == NULL || path.length == 0u) {
        /* The live check (review board W3C3-R1 F3): on a destroyed
         * or never-created manager the dead arenas would otherwise
         * surface the failure as a false SC_OUT_OF_MEMORY after the
         * probe; invalid use is SC_INVALID_ARGUMENT, matching the
         * safe failure of map/unmap/locate on a dead manager. */
        return SC_INVALID_ARGUMENT;
    }

    /*
     * Open the file read-only only to record its current size, then
     * close immediately. The mapping itself is taken later by
     * sc_source_map, so register never holds an fd. The probe is
     * also the only path validator (the wave 1 byte ceiling
     * SC_SOURCE_MAX_PATH_BYTES is gone): a path the kernel or the
     * scstd file layer cannot accept fails HERE with SC_IO_ERROR,
     * per the header storage contract.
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
    /* Platform honesty (review board W3C3-R1 F5; design 3.3):
     * mapping and location arithmetic narrow the recorded size to
     * size_t; on a host where size_t cannot hold the file size,
     * reject loudly here instead of truncating the mapping length
     * later. A tautology on the LP64 profile (design section 1.3).
     */
    if (size > (uint64_t)SIZE_MAX) {
        return SC_OVERFLOW;
    }

    /*
     * Path identity (review R1 finding 9): re-registering the same
     * path returns the EXISTING stable id instead of appending a
     * second record. Repeated #include of one header is the normal
     * case. The first registration's recorded size stays
     * authoritative for the translation unit (id stability beats
     * re-stat), so the freshly probed size of a dedup hit is
     * discarded. The scan runs AFTER the probe (existing order,
     * kept verbatim): every register call revalidates that the path
     * is openable NOW, so a missing include reports SC_IO_ERROR at
     * register time instead of returning a stale id whose failure
     * would surface later, at map time, at a distance. The scan is
     * O(n) per register with n the count of distinct files (O(n^2)
     * total over a translation unit); it is kept deliberately for
     * this checkpoint and the deferral is recorded in plan.md's
     * wave 3 record (a path hash is future work, out of scope
     * here).
     */
    {
        size_t i;
        for (i = 0u; i < mgr->file_count; ++i) {
            if (mgr->records[i].path.length == path.length &&
                sc_memcmp(mgr->records[i].path.data, path.data,
                          path.length) == 0) {
                *file_id = (uint32_t)(i + 1u);
                return SC_OK;
            }
        }
    }

    /* ID-space overflow: loud, never a silent ID wrap (see the
     * SC_SOURCE_ID_SPACE_MAX comment). Placed after the dedup so
     * only distinct paths consume ID space. */
    if (mgr->file_count >= SC_SOURCE_ID_SPACE_MAX) {
        return SC_LIMIT_EXCEEDED;
    }

    /*
     * Copy the path bytes ONCE into the path arena, under a mark:
     * every later failure in this function rewinds to the mark, so a
     * rejected registration leaves no partial path bytes behind, and
     * success commits them. length 0 is already rejected above; the
     * branch exists because a zero-size arena request returns
     * NULL+SC_OK, which the failure test below must not misread.
     */
    SC_ArenaMark path_mark = sc_arena_mark(&mgr->path_arena);
    char *stored = NULL;
    if (path.length != 0u) {
        stored = (char *)sc_arena_alloc(&mgr->path_arena, path.length, 1u);
        if (stored == NULL) {
            sc_arena_rewind(&mgr->path_arena, path_mark);
            return SC_OUT_OF_MEMORY;
        }
        sc_memcpy(stored, path.data, path.length);
    }

    /*
     * Grow the record array when full: initial capacity 16, doubling
     * (16, 32, 64, ...). The replacement array is allocated in
     * records_arena and the live records are copied once; the OLD
     * array stays dead in the arena until destroy (the documented
     * interner discipline: dead arrays from doubling remain until
     * destroy, design section 4.4 rule 6; the waste is bounded by
     * the doubling series and reclaimed at destroy). Slack beyond
     * file_count is uninitialized and never read: every append
     * writes all four record fields, and destroy scans only live
     * records. Growth is not under the path mark (different arena),
     * but every growth failure still rewinds the path mark so no
     * partial registration state survives.
     */
    if (mgr->file_count >= mgr->capacity) {
        size_t new_capacity;
        size_t new_bytes;
        SC_SourceFile *new_records;

        if (mgr->capacity > (SIZE_MAX >> 1u)) {
            /* Doubling would overflow the size space (reachable on
             * 32-bit platforms; on wider ones the ID-space guard
             * bounds capacity far below this). Loud capacity
             * overflow, never a wrapped allocation size. */
            sc_arena_rewind(&mgr->path_arena, path_mark);
            return SC_LIMIT_EXCEEDED;
        }
        new_capacity = (mgr->capacity == 0u)
                           ? (size_t)SC_SOURCE_INITIAL_RECORDS
                           : mgr->capacity << 1u;
        if (!sc_checked_mul(new_capacity, sizeof(SC_SourceFile),
                            &new_bytes)) {
            sc_arena_rewind(&mgr->path_arena, path_mark);
            return SC_OUT_OF_MEMORY;
        }
        new_records = (SC_SourceFile *)sc_arena_alloc(
            &mgr->records_arena, new_bytes, _Alignof(SC_SourceFile));
        if (new_records == NULL) {
            sc_arena_rewind(&mgr->path_arena, path_mark);
            return SC_OUT_OF_MEMORY;
        }
        if (mgr->file_count != 0u) {
            /* Copy size is bounded by the checked new_bytes above:
             * file_count <= the old capacity <= new_capacity. */
            sc_memcpy(new_records, mgr->records,
                      mgr->file_count * sizeof(SC_SourceFile));
        }
        mgr->records = new_records;
        mgr->capacity = new_capacity;
    }

    /* Success: commit the path bytes (releases the mark serial;
     * commit cannot fail for a mark taken in this same call with no
     * intervening arena reset), then append the record. */
    (void)sc_arena_commit(&mgr->path_arena, path_mark);
    {
        SC_SourceFile *file = &mgr->records[mgr->file_count];
        file->path.data = stored;
        file->path.length = path.length;
        file->size = size;
        file->mapping = NULL;
        file->mapped = false;
    }
    mgr->file_count++;
    *file_id = (uint32_t)mgr->file_count;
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
    if (sc_file_open(&handle, file->path, true, false, false, false) !=
        SC_OK) {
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
        (size_t)file_id > mgr->file_count) {
        return SC_INVALID_ARGUMENT;
    }
    const SC_SourceFile *file = &mgr->records[file_id - 1u];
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
    /* Loud, never silent (review board W3C3-R1 F6): the public
     * line and column fields are uint32_t; a file with 2^32 or more
     * newlines, or one line longer than the field, reports
     * SC_OVERFLOW (the status already used for offset > size)
     * instead of wrapping the values. No cache refresh on this
     * path (the scan position is not re-usable anyway). */
    if (newline_count > (uint64_t)UINT32_MAX - 1u ||
        offset - last_newline_end > (uint64_t)UINT32_MAX - 1u) {
        return SC_OVERFLOW;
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
