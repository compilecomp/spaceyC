/*
 * testing/storage/result_store.c — per-run result persistence
 * (c23-compiler-testing-architecture.md sections 13, 14;
 * testing/include/result_store.h).
 *
 * Storage model: artifacts_root/runs/<run-id>/ holds run.json
 * (provenance, written once at creation) and results.jsonl (append
 * only, one JSONL record per result_store_append). The storage layer
 * persists and reads; it never decides whether a compiler is correct
 * (architecture section 3): a record's run_id/test_id/status are the
 * caller's facts and are stored verbatim.
 *
 * Memory model (no malloc anywhere under testing/): the frozen
 * signatures return ResultStore * without an arena parameter, so the
 * store object itself lives in one anonymous owner page mapped
 * through platform_internal_map — the same allocation channel the
 * scstd arena and the capture ownership protocol use (see
 * testing/execution/capture.h and testing/platform/platform.c; the
 * two prototypes are declared locally here because the frozen
 * platform.h owns the public surface). The store owns ONE internal
 * SC_Arena used as scratch for JSON serialization; its buffer chunks
 * are reset (not reallocated) between appends. result_store_destroy
 * tears the arena down and unmaps the owner page. A store validates
 * itself through a magic word; passing a pointer that was not
 * returned by result_store_create is undefined behavior, exactly as
 * it is for free().
 *
 * run_id and the provenance strings are copied into the store (fixed
 * bounded fields): the caller's strings may die right after
 * result_store_create, and results.jsonl must still be appendable.
 * Path bound: components longer than the documented windows make
 * creation fail with NULL (a path that cannot be built cannot be
 * promised).
 *
 * No heap, no stdio, no OS headers. <string.h> is not included
 * because -Iscstd shadows it; byte helpers are local.
 */

#include "testing/include/result_store.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local platform bridge (see the file header)                         */
/* ------------------------------------------------------------------ */

void *platform_internal_map(size_t size);
void platform_internal_unmap(void *addr, size_t size);

/* ------------------------------------------------------------------ */
/* Provenance + serialization (declared locally; the frozen headers    */
/* own the public surface)                                             */
/* ------------------------------------------------------------------ */

const char *ct_provenance_run_json(const char *repo_commit,
                                   const char *host_description,
                                   const char *compiler_versions,
                                   void *arena);
bool ct_jsonl_run_record(const RunRecord *record, SC_Buffer *buffer);

/* ------------------------------------------------------------------ */
/* Store object                                                        */
/* ------------------------------------------------------------------ */

#define CT_STORE_PATH_MAX ((size_t)1024u)
#define CT_STORE_RUN_ID_MAX ((size_t)128u)
#define CT_STORE_MAGIC UINT64_C(0x5253544F52453130) /* "RSTORE10" */

struct ResultStore {
    uint64_t magic;
    SC_Arena arena;       /* serialization scratch (mmap blocks) */
    SC_Buffer buffer;     /* one reusable record buffer over arena */
    char artifacts_root[CT_STORE_PATH_MAX];
    char run_id[CT_STORE_RUN_ID_MAX];
    char run_dir[CT_STORE_PATH_MAX];
    char results_path[CT_STORE_PATH_MAX];
    char run_json_path[CT_STORE_PATH_MAX];
    size_t count;
};

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t store_cstr_len(const char *s)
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

static bool store_copy_bounded(char *dst, size_t capacity,
                               const char *src)
{
    size_t len = store_cstr_len(src);
    size_t i;

    if (src == NULL || len + 1u > capacity) {
        return false;
    }
    for (i = 0u; i <= len; ++i) {
        dst[i] = src[i];
    }
    return true;
}

/*
 * Joins dir and name into dst (capacity bytes). Returns false when
 * the joined path does not fit; the full needed length is checked
 * against the capacity so truncation never happens silently.
 */
static bool store_join(char *dst, size_t capacity, const char *dir,
                       const char *name)
{
    size_t needed = platform_path_join(dir, name, dst, capacity);

    if (needed == (size_t)-1 || needed > capacity) {
        return false;
    }
    return true;
}

static void store_teardown(ResultStore *store)
{
    store->magic = 0u;
    sc_arena_destroy(&store->arena);
    /* munmap rounds the length up to whole pages, so unmapping with
     * the struct size releases exactly the pages platform_internal_map
     * rounded up to (same computation on both sides). */
    platform_internal_unmap(store, sizeof(*store));
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

ResultStore *result_store_create(const char *artifacts_root,
                                 const char *run_id,
                                 const char *repo_commit,
                                 const char *host_description,
                                 const char *compiler_versions)
{
    ResultStore *store;
    char runs_window[CT_STORE_PATH_MAX];
    const char *run_json;

    if (artifacts_root == NULL || artifacts_root[0] == '\0' ||
        run_id == NULL || run_id[0] == '\0') {
        return NULL;
    }

    store = (ResultStore *)platform_internal_map(sizeof(*store));
    if (store == NULL) {
        return NULL;
    }

    if (!store_copy_bounded(store->artifacts_root,
                            sizeof(store->artifacts_root),
                            artifacts_root) ||
        !store_copy_bounded(store->run_id, sizeof(store->run_id),
                            run_id)) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    if (!store_join(runs_window, sizeof(runs_window),
                    store->artifacts_root, "runs") ||
        !store_join(store->run_dir, sizeof(store->run_dir),
                    runs_window, store->run_id) ||
        !store_join(store->results_path, sizeof(store->results_path),
                    store->run_dir, "results.jsonl") ||
        !store_join(store->run_json_path, sizeof(store->run_json_path),
                    store->run_dir, "run.json")) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }

    if (!platform_mkdir_recursive(store->run_dir)) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    if (sc_arena_init(&store->arena, 4096u, 0u) != SC_OK) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }

    /* run.json: the provenance object text; NULL fields become JSON
     * null inside the builder (result_store.h contract). */
    run_json = ct_provenance_run_json(repo_commit, host_description,
                                      compiler_versions,
                                      (void *)&store->arena);
    if (run_json == NULL) {
        store_teardown(store);
        return NULL;
    }
    if (!platform_write_file(store->run_json_path, run_json,
                             store_cstr_len(run_json))) {
        store_teardown(store);
        return NULL;
    }
    if (sc_buffer_init(&store->buffer, &store->arena, 512u) != SC_OK) {
        store_teardown(store);
        return NULL;
    }

    store->count = 0u;
    store->magic = CT_STORE_MAGIC;
    return store;
}

void result_store_destroy(ResultStore *store)
{
    if (store == NULL || store->magic != CT_STORE_MAGIC) {
        return; /* NULL and foreign pointers are a no-op */
    }
    store_teardown(store);
}

bool result_store_append(ResultStore *store, const RunRecord *record)
{
    SC_Bytes bytes;

    if (store == NULL || store->magic != CT_STORE_MAGIC ||
        record == NULL) {
        return false;
    }
    sc_buffer_reset(&store->buffer);
    if (!ct_jsonl_run_record(record, &store->buffer)) {
        return false;
    }
    bytes = sc_buffer_bytes(&store->buffer);
    if (bytes.data == NULL || bytes.length == 0u) {
        return false;
    }
    if (!platform_append_file(store->results_path, bytes.data,
                              bytes.length)) {
        return false;
    }
    ++store->count;
    return true;
}

size_t result_store_count(const ResultStore *store)
{
    if (store == NULL || store->magic != CT_STORE_MAGIC) {
        return 0u;
    }
    return store->count;
}
