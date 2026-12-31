/*
 * testing/storage/failure_store.c — failure record persistence
 * (c23-compiler-testing-architecture.md sections 13, 14;
 * testing/include/result_store.h).
 *
 * Storage model: artifacts/failures/<failure-id>/ holds original.c
 * (the exact source that reproduced the failure), failure.json (the
 * FailureRecord as one JSON object, regenerated on every change),
 * minimized.c once a reduction was accepted, and the per compiler
 * logs candidate.log / gcc.log / clang.log (only the non NULL ones
 * are written). The record stays replayable without any generator
 * (architecture section 13).
 *
 * failure_store_record assigns the id "failure-<epochms>-<seq>"
 * (platform_epoch_ms plus a per store sequence) and returns it as an
 * arena string owned by the store's internal arena, which is never
 * rewound between records, so every returned id stays valid for the
 * store's lifetime.
 *
 * failure.json is written by ct_jsonl_failure_record
 * (testing/storage/jsonl.c) and read back by the strict machine
 * format reader below: compact `{"key":value,...}` with exactly the
 * eleven documented keys, all required, duplicates rejected. The
 * reader accepts the escaper's full output (\", \\, \u00xx) and
 * nothing else; a file that deviates makes the record unreadable
 * (false), which is the honest report for a corrupted record.
 *
 * Memory model (no malloc anywhere under testing/): the store object
 * lives in one anonymous owner page mapped through
 * platform_internal_map (same channel as the scstd arena and the
 * capture ownership protocol; prototypes declared locally because
 * the frozen platform.h owns the public surface). The store owns one
 * internal SC_Arena for id strings and JSON serialization scratch;
 * its buffer is reset between uses. The list snapshot is a fixed
 * 128-entry array inside the store: failure_store_list re-lists
 * artifacts/failures when the cursor restarts at 0, sorts the ids
 * with insertion sort (deterministic, no qsort; same recorded
 * decision as manifest.c), and iterates the snapshot. More than 128
 * failure directories are not iterated (documented fixed bound).
 *
 * Storage never decides compiler correctness (architecture section
 * 3): classification fields are stored and returned verbatim.
 *
 * No heap, no stdio, no OS headers. <string.h> is not included
 * because -Iscstd shadows it; byte helpers are local.
 */

#include "testing/include/result_store.h"
#include "testing/include/platform.h"

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "scstd/memory.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local platform bridge (see the file header)                         */
/* ------------------------------------------------------------------ */

void *platform_internal_map(size_t size);
void *platform_internal_unmap(void *addr, size_t size);
/* The documented release channel for platform_read_file buffers
 * (see testing/corpus/manifest.c for the same local declaration). */
void platform_internal_read_release(char *data);

/* ------------------------------------------------------------------ */
/* Serializer (declared locally; the frozen headers own the surface)   */
/* ------------------------------------------------------------------ */

bool ct_jsonl_failure_record(const FailureRecord *record,
                             SC_Buffer *buffer);

/* ------------------------------------------------------------------ */
/* Store object                                                        */
/* ------------------------------------------------------------------ */

#define CT_FAILURE_PATH_MAX ((size_t)1024u)
#define CT_FAILURE_ID_MAX ((size_t)64u)
#define CT_FAILURE_LIST_MAX ((size_t)128u)
#define CT_FAILURE_MAGIC UINT64_C(0x4641494C53543130) /* "FAILST10" */

struct FailureStore {
    uint64_t magic;
    SC_Arena arena;       /* id strings + serialization scratch */
    SC_Buffer buffer;     /* one reusable record buffer over arena */
    char artifacts_root[CT_FAILURE_PATH_MAX];
    char failures_dir[CT_FAILURE_PATH_MAX];
    uint64_t seq;
    /* List snapshot (rebuilt when a caller restarts at cursor 0). */
    char ids[CT_FAILURE_LIST_MAX][CT_FAILURE_ID_MAX];
    size_t id_count;
};

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t failure_cstr_len(const char *s)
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

static int failure_cstr_compare(const char *a, const char *b)
{
    size_t i = 0u;

    while (a[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

static bool failure_copy_bounded(char *dst, size_t capacity,
                                 const char *src)
{
    size_t len = failure_cstr_len(src);
    size_t i;

    if (src == NULL || len + 1u > capacity) {
        return false;
    }
    for (i = 0u; i <= len; ++i) {
        dst[i] = src[i];
    }
    return true;
}

static bool failure_join(char *dst, size_t capacity, const char *dir,
                         const char *name)
{
    size_t needed = platform_path_join(dir, name, dst, capacity);

    if (needed == (size_t)-1 || needed > capacity) {
        return false;
    }
    return true;
}

static size_t failure_format_u64(char *dst, size_t capacity,
                                 uint64_t value)
{
    char digits[20];
    size_t count = 0u;
    size_t used = 0u;

    do {
        digits[count] = (char)('0' + (value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));

    if (count + 1u > capacity) {
        return 0u;
    }
    while (count != 0u) {
        dst[used++] = digits[count - 1u];
        --count;
    }
    dst[used] = '\0';
    return used;
}

static void failure_teardown(FailureStore *store)
{
    store->magic = 0u;
    sc_arena_destroy(&store->arena);
    /* munmap rounds the length up to whole pages, releasing exactly
     * the pages platform_internal_map rounded up to. */
    platform_internal_unmap(store, sizeof(*store));
}

/* Arena copy into the store's arena (id strings: store lifetime;
 * the arena is never rewound between records). */
static const char *failure_arena_strdup(FailureStore *store,
                                        const char *text, size_t len)
{
    char *copy = (char *)sc_arena_alloc(&store->arena, len + 1u,
                                        (size_t)1u);
    size_t i;

    if (copy == NULL) {
        return NULL;
    }
    for (i = 0u; i < len; ++i) {
        copy[i] = text[i];
    }
    copy[len] = '\0';
    return copy;
}

/* ------------------------------------------------------------------ */
/* Strict JSON reader (machine format of ct_jsonl_failure_record)      */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *p;
    const char *end;
    bool failed;
} JsonScan;

static void json_expect(JsonScan *s, char c)
{
    if (s->failed || s->p >= s->end || *s->p != c) {
        s->failed = true;
        return;
    }
    ++s->p;
}

static void json_skip_ws(JsonScan *s)
{
    while (s->p < s->end) {
        char c = *s->p;

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++s->p;
        } else {
            break;
        }
    }
}

static bool json_hex_value(char c, unsigned *out)
{
    if (c >= '0' && c <= '9') {
        *out = (unsigned)(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        *out = (unsigned)(c - 'a') + 10u;
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        *out = (unsigned)(c - 'A') + 10u;
        return true;
    }
    return false;
}

/*
 * One JSON string. dst == NULL discards the content (skip mode).
 * The escaper's full output is accepted: \", \\, \/, \b, \f, \n, \r,
 * \t, and \uXXXX with code points up to 0x00ff (the writer never
 * emits larger escapes; non-ASCII passes through as raw bytes).
 * Anything else fails the scan.
 */
static bool json_parse_string(JsonScan *s, char *dst, size_t capacity,
                              size_t *len_out)
{
    size_t len = 0u;

    json_expect(s, '"');
    if (s->failed) {
        return false;
    }
    while (s->p < s->end) {
        char c = *s->p;
        char decoded = c;
        bool escape = false;

        ++s->p;
        if (c == '"') {
            if (dst != NULL) {
                dst[len] = '\0';
            }
            *len_out = len;
            return true;
        }
        if (c == '\\') {
            char e;

            escape = true;
            if (s->p >= s->end) {
                return false;
            }
            e = *s->p;
            ++s->p;
            switch (e) {
            case '"':
            case '\\':
            case '/':
                decoded = e;
                break;
            case 'b':
                decoded = (char)0x08;
                break;
            case 'f':
                decoded = (char)0x0c;
                break;
            case 'n':
                decoded = (char)0x0a;
                break;
            case 'r':
                decoded = (char)0x0d;
                break;
            case 't':
                decoded = (char)0x09;
                break;
            case 'u': {
                unsigned code = 0u;
                int i;

                for (i = 0; i < 4; ++i) {
                    unsigned digit;

                    if (s->p >= s->end ||
                        !json_hex_value(*s->p, &digit)) {
                        return false;
                    }
                    code = code * 16u + digit;
                    ++s->p;
                }
                if (code > 0xffu) {
                    return false; /* the writer never emits these */
                }
                decoded = (char)code;
                break;
            }
            default:
                return false;
            }
        }
        if (dst != NULL) {
            if (len + 1u >= capacity) {
                return false; /* does not fit the fixed field */
            }
            dst[len] = decoded;
        }
        ++len;
        (void)escape;
    }
    return false; /* unterminated string */
}

/* Unsigned decimal (with optional '-'; the writer only stores
 * non-negative seeds, the reader stays tolerant of a sign). */
static bool json_parse_number(JsonScan *s, uint64_t *out)
{
    uint64_t value = 0u;
    bool negative = false;

    if (s->failed || s->p >= s->end) {
        return false;
    }
    if (*s->p == '-') {
        negative = true;
        ++s->p;
    }
    if (s->p >= s->end || *s->p < '0' || *s->p > '9') {
        return false;
    }
    while (s->p < s->end && *s->p >= '0' && *s->p <= '9') {
        unsigned digit = (unsigned)(*s->p - '0');

        if (value > (UINT64_MAX - (uint64_t)digit) / 10u) {
            return false;
        }
        value = value * 10u + (uint64_t)digit;
        ++s->p;
    }
    if (negative && value != 0u) {
        return false; /* ids and seeds are never negative */
    }
    *out = value;
    return true;
}

static bool json_parse_bool(JsonScan *s, bool *out)
{
    static const char literal_true[4] = {'t', 'r', 'u', 'e'};
    static const char literal_false[5] = {'f', 'a', 'l', 's', 'e'};
    size_t i;

    if (s->failed || s->p >= s->end) {
        return false;
    }
    if (*s->p == 't') {
        for (i = 0u; i < sizeof(literal_true); ++i) {
            if (s->p >= s->end || *s->p != literal_true[i]) {
                return false;
            }
            ++s->p;
        }
        if (out != NULL) {
            *out = true;
        }
        return true;
    }
    if (*s->p == 'f') {
        for (i = 0u; i < sizeof(literal_false); ++i) {
            if (s->p >= s->end || *s->p != literal_false[i]) {
                return false;
            }
            ++s->p;
        }
        if (out != NULL) {
            *out = false;
        }
        return true;
    }
    return false;
}

/* The eleven documented keys, in serializer order. */
enum {
    FJK_FAILURE_ID = 0,
    FJK_TEST_ID,
    FJK_CLASSIFICATION,
    FJK_COMPILER,
    FJK_OPTIMIZATION,
    FJK_OBSERVED,
    FJK_CONFIRMED,
    FJK_MINIMIZED,
    FJK_GENERATOR,
    FJK_SEED,
    FJK_REASON,
    FJK_COUNT
};

static const char *const failure_json_keys[FJK_COUNT] = {
    "failure_id", "test_id", "classification", "compiler",
    "optimization", "observed", "confirmed", "minimized", "generator",
    "seed", "reason"
};

static int failure_json_key_index(const char *key, size_t len)
{
    int i;

    for (i = 0; i < FJK_COUNT; ++i) {
        size_t lit_len = failure_cstr_len(failure_json_keys[i]);
        size_t j;

        if (len != lit_len) {
            continue;
        }
        for (j = 0u; j < len; ++j) {
            if (key[j] != failure_json_keys[i][j]) {
                break;
            }
        }
        if (j == len) {
            return i;
        }
    }
    return -1;
}

/*
 * Parses the whole failure.json into record. Strict: all eleven keys
 * required, each exactly once, nothing but whitespace after the
 * closing brace.
 */
static bool failure_parse_json(const char *data, size_t size,
                               FailureRecord *record)
{
    JsonScan s;
    uint16_t seen = 0u;
    char key[32];
    size_t key_len = 0u;
    char enum_buf[64];
    size_t enum_len = 0u;

    s.p = data;
    s.end = data + size;
    s.failed = false;
    sc_memset(record, 0, sizeof(*record));

    json_expect(&s, '{');
    json_skip_ws(&s);
    while (!s.failed) {
        int index;

        if (s.p < s.end && *s.p == '}') {
            ++s.p;
            break;
        }
        if (!json_parse_string(&s, key, sizeof(key), &key_len)) {
            return false;
        }
        json_skip_ws(&s);
        json_expect(&s, ':');
        json_skip_ws(&s);
        index = failure_json_key_index(key, key_len);
        if (index < 0 || (seen & (uint16_t)(1u << index)) != 0u) {
            return false; /* unknown or duplicate key */
        }
        seen |= (uint16_t)(1u << index);
        switch (index) {
        case FJK_FAILURE_ID:
            if (!json_parse_string(&s, record->failure_id,
                                   sizeof(record->failure_id),
                                   &enum_len)) {
                return false;
            }
            break;
        case FJK_TEST_ID:
            if (!json_parse_string(&s, record->test_id,
                                   sizeof(record->test_id),
                                   &enum_len)) {
                return false;
            }
            break;
        case FJK_CLASSIFICATION:
            if (!json_parse_string(&s, enum_buf, sizeof(enum_buf),
                                   &enum_len) ||
                !failure_class_parse(enum_buf, enum_len,
                                     &record->classification)) {
                return false;
            }
            break;
        case FJK_COMPILER:
            if (!json_parse_string(&s, enum_buf, sizeof(enum_buf),
                                   &enum_len) ||
                !compiler_kind_parse(enum_buf, enum_len,
                                     &record->compiler)) {
                return false;
            }
            break;
        case FJK_OPTIMIZATION:
            if (!json_parse_string(&s, enum_buf, sizeof(enum_buf),
                                   &enum_len) ||
                !optimization_level_parse(enum_buf, enum_len,
                                          &record->optimization)) {
                return false;
            }
            break;
        case FJK_OBSERVED:
            if (!json_parse_string(&s, enum_buf, sizeof(enum_buf),
                                   &enum_len) ||
                !test_status_parse(enum_buf, enum_len,
                                   &record->observed)) {
                return false;
            }
            break;
        case FJK_CONFIRMED:
            if (!json_parse_bool(&s, &record->confirmed)) {
                return false;
            }
            break;
        case FJK_MINIMIZED:
            if (!json_parse_bool(&s, &record->minimized)) {
                return false;
            }
            break;
        case FJK_GENERATOR:
            if (!json_parse_string(&s, record->generator,
                                   sizeof(record->generator),
                                   &enum_len)) {
                return false;
            }
            break;
        case FJK_SEED:
            if (!json_parse_number(&s, &record->seed)) {
                return false;
            }
            break;
        case FJK_REASON:
            if (!json_parse_string(&s, record->skip_like_reason,
                                   sizeof(record->skip_like_reason),
                                   &enum_len)) {
                return false;
            }
            break;
        default:
            return false; /* unreachable: index validated above */
        }
        json_skip_ws(&s);
        if (s.p < s.end && *s.p == ',') {
            ++s.p;
            json_skip_ws(&s);
            continue;
        }
        if (s.p < s.end && *s.p == '}') {
            ++s.p;
            break;
        }
        return false;
    }
    if (s.failed || seen != (uint16_t)0x07ffu) {
        return false; /* every one of the eleven keys is required */
    }
    json_skip_ws(&s);
    if (s.p != s.end) {
        return false; /* trailing garbage */
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

/*
 * Reads and parses <failures_dir>/<failure_id>/failure.json into
 * record_out. False when the directory, the file, or the record is
 * missing or malformed.
 */
static bool failure_load_record(FailureStore *store,
                                const char *failure_id,
                                FailureRecord *record_out)
{
    char dir_window[CT_FAILURE_PATH_MAX];
    char file_window[CT_FAILURE_PATH_MAX];
    char *data = NULL;
    size_t size = 0u;
    bool ok;

    if (!failure_join(dir_window, sizeof(dir_window),
                      store->failures_dir, failure_id) ||
        !failure_join(file_window, sizeof(file_window), dir_window,
                      "failure.json")) {
        return false;
    }
    if (!platform_read_file(file_window, &data, &size)) {
        return false;
    }
    ok = failure_parse_json(data, size, record_out);
    platform_internal_read_release(data);
    if (!ok) {
        return false;
    }
    /* Integrity: the record inside the directory must carry the
     * directory's id (a mismatch is a corrupted record, and storage
     * reports it instead of papering over it). */
    {
        size_t want_len = failure_cstr_len(failure_id);
        size_t have_len = failure_cstr_len(record_out->failure_id);
        size_t i;

        if (want_len != have_len) {
            return false;
        }
        for (i = 0u; i < want_len; ++i) {
            if (failure_id[i] != record_out->failure_id[i]) {
                return false;
            }
        }
    }
    return true;
}

/* Writes one log file when its content pointer is non NULL. */
static bool failure_write_optional_log(const char *dir_window,
                                       const char *file_name,
                                       const char *content)
{
    char file_window[CT_FAILURE_PATH_MAX];

    if (content == NULL) {
        return true;
    }
    if (!failure_join(file_window, sizeof(file_window), dir_window,
                      file_name)) {
        return false;
    }
    return platform_write_file(file_window, content,
                               failure_cstr_len(content));
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

FailureStore *failure_store_create(const char *artifacts_root)
{
    FailureStore *store;

    if (artifacts_root == NULL || artifacts_root[0] == '\0') {
        return NULL;
    }
    store = (FailureStore *)platform_internal_map(sizeof(*store));
    if (store == NULL) {
        return NULL;
    }
    if (!failure_copy_bounded(store->artifacts_root,
                              sizeof(store->artifacts_root),
                              artifacts_root) ||
        !failure_join(store->failures_dir, sizeof(store->failures_dir),
                      store->artifacts_root, "failures")) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    /* Create the layout eagerly so an empty store still owns
     * artifacts/failures/ (documented decision). */
    if (!platform_mkdir_recursive(store->failures_dir)) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    if (sc_arena_init(&store->arena, 4096u, 0u) != SC_OK) {
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    if (sc_buffer_init(&store->buffer, &store->arena, 512u) != SC_OK) {
        sc_arena_destroy(&store->arena);
        platform_internal_unmap(store, sizeof(*store));
        return NULL;
    }
    store->seq = 0u;
    store->id_count = 0u;
    store->magic = CT_FAILURE_MAGIC;
    return store;
}

void failure_store_destroy(FailureStore *store)
{
    if (store == NULL || store->magic != CT_FAILURE_MAGIC) {
        return;
    }
    failure_teardown(store);
}

const char *failure_store_record(FailureStore *store,
                                 const FailureRecord *record,
                                 const char *original_source,
                                 const char *candidate_log,
                                 const char *gcc_log,
                                 const char *clang_log)
{
    char id_window[CT_FAILURE_ID_MAX];
    char dir_window[CT_FAILURE_PATH_MAX];
    char file_window[CT_FAILURE_PATH_MAX];
    const char *id;
    FailureRecord stored;
    SC_Bytes bytes;
    uint64_t epoch;
    size_t used;

    if (store == NULL || store->magic != CT_FAILURE_MAGIC ||
        record == NULL || original_source == NULL) {
        return NULL;
    }

    /* id: "failure-<epochms>-<seq>"; fits the 64-byte field (the
     * arithmetic maximum is 8 + 20 + 1 + 20 + 1 = 50 bytes). */
    epoch = platform_epoch_ms();
    ++store->seq;
    used = (size_t)failure_format_u64(id_window + 8u,
                                      sizeof(id_window) - 8u, epoch);
    if (used == 0u) {
        return NULL;
    }
    id_window[0] = 'f';
    id_window[1] = 'a';
    id_window[2] = 'i';
    id_window[3] = 'l';
    id_window[4] = 'u';
    id_window[5] = 'r';
    id_window[6] = 'e';
    id_window[7] = '-';
    id_window[8u + used] = '-';
    if (failure_format_u64(id_window + 9u + used,
                           sizeof(id_window) - 9u - used,
                           store->seq) == 0u) {
        return NULL;
    }
    id = failure_arena_strdup(store, id_window,
                              failure_cstr_len(id_window));
    if (id == NULL) {
        return NULL;
    }

    if (!failure_join(dir_window, sizeof(dir_window),
                      store->failures_dir, id)) {
        return NULL;
    }
    if (!platform_mkdir_recursive(dir_window)) {
        return NULL;
    }

    if (!failure_join(file_window, sizeof(file_window), dir_window,
                      "original.c") ||
        !platform_write_file(file_window, original_source,
                             failure_cstr_len(original_source)) ||
        !failure_write_optional_log(dir_window, "candidate.log",
                                    candidate_log) ||
        !failure_write_optional_log(dir_window, "gcc.log", gcc_log) ||
        !failure_write_optional_log(dir_window, "clang.log",
                                    clang_log)) {
        platform_remove_tree(dir_window);
        return NULL;
    }

    /* failure.json carries the store assigned id. */
    stored = *record;
    if (!failure_copy_bounded(stored.failure_id,
                              sizeof(stored.failure_id), id)) {
        platform_remove_tree(dir_window);
        return NULL;
    }
    sc_buffer_reset(&store->buffer);
    if (!ct_jsonl_failure_record(&stored, &store->buffer)) {
        platform_remove_tree(dir_window);
        return NULL;
    }
    bytes = sc_buffer_bytes(&store->buffer);
    if (bytes.data == NULL || bytes.length == 0u) {
        platform_remove_tree(dir_window);
        return NULL;
    }
    if (!failure_join(file_window, sizeof(file_window), dir_window,
                      "failure.json") ||
        !platform_write_file(file_window, bytes.data, bytes.length)) {
        platform_remove_tree(dir_window);
        return NULL;
    }
    return id;
}

bool failure_store_load(FailureStore *store, const char *failure_id,
                        FailureRecord *record_out, char **original_out,
                        size_t *original_size_out, void *arena)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char dir_window[CT_FAILURE_PATH_MAX];
    char file_window[CT_FAILURE_PATH_MAX];
    char *data = NULL;
    size_t size = 0u;
    char *copy;
    size_t i;

    if (store == NULL || store->magic != CT_FAILURE_MAGIC ||
        failure_id == NULL || record_out == NULL ||
        original_out == NULL || ar == NULL) {
        return false;
    }
    *original_out = NULL;

    if (!failure_join(dir_window, sizeof(dir_window),
                      store->failures_dir, failure_id) ||
        !failure_join(file_window, sizeof(file_window), dir_window,
                      "original.c")) {
        return false;
    }
    if (!platform_read_file(file_window, &data, &size)) {
        return false;
    }
    copy = (char *)sc_arena_alloc(ar, size + 1u, (size_t)1u);
    if (copy == NULL) {
        platform_internal_read_release(data);
        return false;
    }
    for (i = 0u; i < size; ++i) {
        copy[i] = data[i];
    }
    copy[size] = '\0';
    platform_internal_read_release(data);

    if (!failure_load_record(store, failure_id, record_out)) {
        return false;
    }
    *original_out = copy;
    /* The BYTE length (review board W4-R4 F6): NUL bytes inside the
     * source are content, not terminators. */
    if (original_size_out != NULL) {
        *original_size_out = size;
    }
    return true;
}

bool failure_store_set_minimized(FailureStore *store,
                                 const char *failure_id,
                                 const char *minimized_source)
{
    char dir_window[CT_FAILURE_PATH_MAX];
    char file_window[CT_FAILURE_PATH_MAX];
    FailureRecord record;
    SC_Bytes bytes;

    if (store == NULL || store->magic != CT_FAILURE_MAGIC ||
        failure_id == NULL || minimized_source == NULL) {
        return false;
    }
    if (!failure_load_record(store, failure_id, &record)) {
        return false;
    }
    record.minimized = true;

    if (!failure_join(dir_window, sizeof(dir_window),
                      store->failures_dir, failure_id) ||
        !failure_join(file_window, sizeof(file_window), dir_window,
                      "minimized.c") ||
        !platform_write_file(file_window, minimized_source,
                             failure_cstr_len(minimized_source))) {
        return false;
    }

    /* failure.json is rewritten last: it is the commit point that
     * records minimized = true (platform_write_file is atomic). */
    sc_buffer_reset(&store->buffer);
    if (!ct_jsonl_failure_record(&record, &store->buffer)) {
        return false;
    }
    bytes = sc_buffer_bytes(&store->buffer);
    if (bytes.data == NULL || bytes.length == 0u) {
        return false;
    }
    if (!failure_join(file_window, sizeof(file_window), dir_window,
                      "failure.json") ||
        !platform_write_file(file_window, bytes.data, bytes.length)) {
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* List iteration                                                      */
/* ------------------------------------------------------------------ */

static bool failure_list_visitor(const char *name, bool is_dir,
                                 void *user)
{
    FailureStore *store = (FailureStore *)user;

    if (!is_dir) {
        return true;
    }
    if (store->id_count < CT_FAILURE_LIST_MAX &&
        failure_copy_bounded(store->ids[store->id_count],
                             CT_FAILURE_ID_MAX, name)) {
        ++store->id_count;
    }
    /* Entries beyond the fixed snapshot bound are skipped (the bound
     * is documented in the file header). */
    return true;
}

/* Insertion sort over the snapshot (deterministic, no qsort; the
 * same recorded decision as manifest.c). */
static void failure_sort_ids(char ids[CT_FAILURE_LIST_MAX][CT_FAILURE_ID_MAX],
                             size_t count)
{
    size_t i = 1u;

    while (i < count) {
        char key[CT_FAILURE_ID_MAX];
        size_t j = i;

        failure_copy_bounded(key, sizeof(key), ids[i]);
        while (j > 0u &&
               failure_cstr_compare(ids[j - 1u], key) > 0) {
            failure_copy_bounded(ids[j], CT_FAILURE_ID_MAX,
                                 ids[j - 1u]);
            --j;
        }
        failure_copy_bounded(ids[j], CT_FAILURE_ID_MAX, key);
        ++i;
    }
}

bool failure_store_list(FailureStore *store, size_t *cursor,
                        const char **id_out)
{
    if (store == NULL || store->magic != CT_FAILURE_MAGIC ||
        cursor == NULL || id_out == NULL) {
        return false;
    }
    if (*cursor == 0u) {
        /* Fresh iteration: re-list and sort the snapshot. */
        store->id_count = 0u;
        if (!platform_list_directory(store->failures_dir,
                                     failure_list_visitor, store)) {
            return false;
        }
        failure_sort_ids(store->ids, store->id_count);
    }
    if (*cursor >= store->id_count) {
        return false; /* end */
    }
    *id_out = store->ids[*cursor];
    ++*cursor;
    return true;
}
