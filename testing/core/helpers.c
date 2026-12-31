/*
 * testing/core/helpers.c — the ct_internal.h utility surface:
 * checked arithmetic, buffer text appends, arena string copies, the
 * harness arena, and the local cstr helpers. One implementation
 * file, no state beyond the lazily initialized harness arena.
 *
 * No heap, no stdio, no OS headers.
 */

#include "testing/core/ct_internal.h"

#include <stddef.h>

/* ---- checked arithmetic -------------------------------------------------- */

bool ct_checked_add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (out == NULL || a > UINT64_MAX - b) {
        return false;
    }
    *out = a + b;
    return true;
}

bool ct_checked_mul_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (out == NULL || (a != 0u && b > UINT64_MAX / a)) {
        return false;
    }
    *out = a * b;
    return true;
}

/* ---- cstr helpers --------------------------------------------------------- */

size_t ct_cstr_len(const char *s)
{
    size_t n = 0u;

    if (s == NULL) {
        return 0u;
    }
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

bool ct_cstr_equal(const char *a, const char *b)
{
    size_t i = 0u;

    if (a == NULL || b == NULL) {
        return a == b;
    }
    while (a[i] != '\0' && b[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

bool ct_cstr_contains(const char *haystack, const char *needle)
{
    size_t h;
    size_t n;

    if (haystack == NULL || needle == NULL) {
        return false;
    }
    h = ct_cstr_len(haystack);
    n = ct_cstr_len(needle);
    if (n == 0u) {
        return true;
    }
    if (h < n) {
        return false;
    }
    for (h = 0u; haystack[h] != '\0'; ++h) {
        size_t j = 0u;

        while (needle[j] != '\0' &&
               haystack[h + j] == needle[j]) {
            ++j;
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

/* ---- buffer appends ------------------------------------------------------- */

bool ct_append_str(SC_Buffer *out, const char *text)
{
    if (out == NULL) {
        return false;
    }
    if (text == NULL) {
        return true; /* nothing to add is not a failure */
    }
    return sc_buffer_append(out, text, ct_cstr_len(text)) == SC_OK;
}

bool ct_append_char(SC_Buffer *out, char c)
{
    if (out == NULL) {
        return false;
    }
    return sc_buffer_append_byte(out, (uint8_t)c) == SC_OK;
}

bool ct_append_u64(SC_Buffer *out, uint64_t value)
{
    char digits[20];
    size_t count = 0u;

    if (out == NULL) {
        return false;
    }
    do {
        digits[count++] =
            (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));
    while (count != 0u) {
        if (!ct_append_char(out, digits[--count])) {
            return false;
        }
    }
    return true;
}

bool ct_append_i64(SC_Buffer *out, int64_t value)
{
    if (out == NULL) {
        return false;
    }
    if (value < 0) {
        if (!ct_append_char(out, '-')) {
            return false;
        }
        if (value == INT64_MIN) {
            return ct_append_u64(out, UINT64_C(9223372036854775808));
        }
        return ct_append_u64(out, (uint64_t)(-value));
    }
    return ct_append_u64(out, (uint64_t)value);
}

/* ---- arena string copies --------------------------------------------------- */

char *ct_strdup(void *arena, const char *text)
{
    return ct_strndup(arena, text, ct_cstr_len(text));
}

char *ct_strndup(void *arena, const char *text, size_t length)
{
    SC_Arena *ar = (SC_Arena *)arena;
    char *copy;

    if (ar == NULL || text == NULL) {
        return NULL;
    }
    copy = (char *)sc_arena_alloc(ar, length + 1u, (size_t)1u);
    if (copy == NULL) {
        return NULL;
    }
    {
        size_t i;

        for (i = 0u; i < length; ++i) {
            copy[i] = text[i];
        }
    }
    copy[length] = '\0';
    return copy;
}

/* ---- the harness arena ------------------------------------------------------ */

SC_Arena *ct_harness_arena(void)
{
    static SC_Arena harness;
    static bool initialized = false;

    if (!initialized) {
        if (sc_arena_init(&harness, 0u, 0u) != SC_OK) {
            return NULL;
        }
        initialized = true;
    }
    return &harness;
}
