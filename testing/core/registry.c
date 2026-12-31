/*
 * testing/core/registry.c — the manifest registry
 * (architecture sections 3, 7, 10; ct_internal.h contract).
 *
 * Fixed capacity (4096): overflow is an infrastructure error the
 * runner surfaces, never a silent truncation. Discovery delegates
 * the walk to the corpus layer (manifest_discover: recursive
 * *.ctest walk, suite filter, malformed manifests collected as
 * messages because discovery must continue). ct_registry_sort is the
 * registry's own id-order guarantee (insertion sort; qsort is
 * deliberately not used anywhere in the harness — deterministic,
 * stable, no libc callback indirection; corpus sizes are hundreds to
 * low thousands).
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include "testing/include/manifest.h"
#include "testing/include/platform.h"

#include <stddef.h>

#define CT_REGISTRY_CAPACITY ((size_t)4096u)

/* ---- init / add ------------------------------------------------------- */

bool ct_registry_init(CtRegistry *registry, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;

    if (registry == NULL || ar == NULL) {
        return false;
    }
    registry->items = (TestManifest *)sc_arena_alloc_zero(
        ar, CT_REGISTRY_CAPACITY * sizeof(TestManifest),
        (size_t)_Alignof(TestManifest));
    if (registry->items == NULL) {
        return false;
    }
    registry->count = 0u;
    registry->capacity = CT_REGISTRY_CAPACITY;
    registry->bad_messages = NULL;
    registry->bad_count = 0u;
    registry->arena = arena;
    return true;
}

bool ct_registry_add(CtRegistry *registry, const TestManifest *manifest)
{
    if (registry == NULL || manifest == NULL) {
        return false;
    }
    if (registry->count >= registry->capacity) {
        return false; /* surfaced by the caller as an infra error */
    }
    registry->items[registry->count] = *manifest;
    ++registry->count;
    return true;
}

/* ---- sort ------------------------------------------------------------- */

void ct_registry_sort(CtRegistry *registry)
{
    size_t i;

    if (registry == NULL) {
        return;
    }
    for (i = 1u; i < registry->count; ++i) {
        TestManifest key = registry->items[i];
        size_t j = i;

        while (j > 0u) {
            const char *a = registry->items[j - 1u].id;
            const char *b = key.id;
            size_t k = 0u;

            /*
             * Byte-lexicographic order with the prefix rule matching
             * ct_ids_find (review board W4-R3 F6: the previous
             * comparator ordered a PREFIX id AFTER its extension —
             * c23.preprocessing.paste after paste_object — breaking
             * the file's own id-order guarantee). a sorts after b
             * when a is longer with b as a prefix, or the first
             * differing byte of a is greater.
             */
            if (a == NULL) {
                break; /* NULL sorts first: key stays put */
            }
            if (b == NULL) {
                registry->items[j] = registry->items[j - 1u];
                --j;
                continue;
            }
            while (a[k] != '\0' && b[k] != '\0' && a[k] == b[k]) {
                ++k;
            }
            if (b[k] == '\0' ||
                (a[k] != '\0' && a[k] > b[k])) {
                break; /* a <= b: insertion point found */
            }
            registry->items[j] = registry->items[j - 1u];
            --j;
        }
        registry->items[j] = key;
    }
}

/* ---- discovery --------------------------------------------------------- */

bool ct_registry_discover(CtRegistry *registry, const CtConfig *config,
                          void *arena)
{
    DiscoveryErrors bad;
    TestManifest *found = NULL;
    size_t found_count = 0u;
    size_t i;

    if (registry == NULL || config == NULL || arena == NULL) {
        return false;
    }
    bad.messages = NULL;
    bad.count = 0u;
    if (!manifest_discover(config->repo_root, config->suite_filter,
                           &found, &found_count, &bad, arena)) {
        return false;
    }
    for (i = 0u; i < found_count; ++i) {
        if (!ct_registry_add(registry, &found[i])) {
            return false; /* capacity: the runner reports it */
        }
    }
    /* manifest.h owns the char** shape; the registry exposes a
     * read-only view. */
    registry->bad_messages = (const char *const *)bad.messages;
    registry->bad_count = bad.count;
    ct_registry_sort(registry);
    return true;
}
