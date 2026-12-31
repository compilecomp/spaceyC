/*
 * testing/reduction/predicates.c — the file-content predicate driver
 * (architecture section 13; reduction_internal.h).
 *
 * The frozen ReductionPredicate hands the checker ONE contiguous
 * candidate buffer. Real predicates (the future compile-and-compare
 * driver) stage the candidate on disk exactly like a curated test
 * source, so the driver provided here does the same and is what the
 * reduction self tests use: write candidate -> load file -> call the
 * user's check with the loaded contents and length. This proves the
 * reducer only ever produces bytes that survive a full file
 * round-trip (including the empty candidate) and that the input file
 * itself is never the staging file.
 *
 * No heap, no stdio: staging uses platform_write_file (atomic) and
 * loading uses platform_read_file; read results are borrowed from the
 * platform layer's internal read arena (the frozen platform.h has no
 * destroy function — the documented resolution is that results
 * accumulate there and callers copy what they keep).
 */

#include "testing/reduction/reduction_internal.h"

#include "testing/include/platform.h"

#include <stddef.h>

bool file_content_driver_accept(const char *candidate_source,
                               size_t length, void *context)
{
    FileContentDriver *driver = (FileContentDriver *)context;
    const char *bytes = candidate_source;
    char empty = '\0';
    char *loaded = NULL;
    size_t loaded_size = 0u;
    bool ok;

    if (driver == NULL || driver->check == NULL ||
        driver->scratch_path == NULL) {
        return false;
    }
    if (bytes == NULL && length != 0u) {
        return false;
    }
    if (bytes == NULL) {
        /* Empty candidate: a stable, never-dereferenced pointer. */
        bytes = &empty;
    }

    if (!platform_write_file(driver->scratch_path, bytes, length)) {
        return false;
    }
    if (!platform_read_file(driver->scratch_path, &loaded,
                            &loaded_size)) {
        return false;
    }

    ok = driver->check(loaded, loaded_size, driver->check_context);
    /* `loaded` is borrowed from the platform read arena (the frozen
     * platform.h has no destroy function; results accumulate in the
     * platform layer's internal arena for the harness lifetime). The
     * check has already copied anything it must keep. */
    (void)loaded;
    return ok;
}

bool file_content_predicate_init(ReductionPredicate *predicate,
                                 FileContentDriver *driver,
                                 const char *scratch_path,
                                 bool (*check)(const char *contents,
                                               size_t length,
                                               void *context),
                                 void *check_context)
{
    if (predicate == NULL || driver == NULL || scratch_path == NULL ||
        scratch_path[0] == '\0' || check == NULL) {
        return false;
    }
    driver->scratch_path = scratch_path;
    driver->check = check;
    driver->check_context = check_context;
    predicate->accept = file_content_driver_accept;
    predicate->context = driver;
    return true;
}
