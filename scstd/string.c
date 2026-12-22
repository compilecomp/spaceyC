/*
 * scstd/string.c — explicit-length string primitives (design section
 * 4.6; C-standard rules 30.2, 22.1, 61).
 *
 * Every function operates on the SC_String (pointer, length) view; no
 * function may read past `length` (rule 30.2), no NUL termination is
 * assumed anywhere, and no stdio/malloc is used. String data is a
 * borrowed bounded view: copies exist only where the interface demands
 * them (sc_str_to_cstr bridges to a NUL-terminated scratch buffer).
 *
 * sc_hash_string is FNV-1a 64-bit over the EXACT bytes of the view:
 *   hash = 0xcbf29ce484222325
 *   for each byte: hash ^= byte; hash *= 0x100000001b3
 * Unsigned multiply wraps, which is defined behavior and required by
 * the algorithm. Deterministic within one build; no randomization for
 * the single-process compiler (design 4.6).
 */

#include "string.h"

#define SC_FNV_OFFSET_BASIS ((uint64_t)0xcbf29ce484222325ull)
#define SC_FNV_PRIME         ((uint64_t)0x100000001b3ull)

size_t sc_strlen(SC_String s)
{
    return s.length;
}

bool sc_str_equal(SC_String a, SC_String b)
{
    size_t i;

    if (a.length != b.length) {
        return false; /* lengths first: never compares past either view */
    }
    if (a.length == 0u) {
        return true; /* includes NULL/0 views: equal by emptiness */
    }
    if (a.data == NULL || b.data == NULL) {
        return false; /* nonzero length with NULL data is not equal */
    }
    for (i = 0u; i < a.length; ++i) {
        if (a.data[i] != b.data[i]) {
            return false;
        }
    }
    return true;
}

uint64_t sc_hash_string(SC_String s)
{
    uint64_t hash = SC_FNV_OFFSET_BASIS;
    size_t i;

    for (i = 0u; i < s.length; ++i) {
        hash ^= (uint64_t)(unsigned char)s.data[i];
        hash *= SC_FNV_PRIME;
    }
    return hash;
}

SC_String sc_str_slice(SC_String s, size_t offset, size_t length)
{
    SC_String out;

    /* Checked offset+length: any view overrun returns {NULL, 0}. */
    if (offset > s.length || length > s.length - offset) {
        out.data = NULL;
        out.length = 0u;
        return out;
    }
    out.data = s.data + offset;
    out.length = length;
    return out;
}

bool sc_str_starts_with(SC_String s, SC_String prefix)
{
    size_t i;

    if (prefix.length > s.length) {
        return false; /* longer prefix can never match */
    }
    for (i = 0u; i < prefix.length; ++i) {
        if (s.data[i] != prefix.data[i]) {
            return false;
        }
    }
    return true;
}

bool sc_str_to_cstr(SC_String s, char *dst, size_t capacity)
{
    size_t i;

    /* Capacity checked FIRST: need length + 1 bytes for copy + NUL.
     * Written as capacity <= length so a SIZE_MAX-length view cannot
     * wrap the length + 1 computation. */
    if (dst == NULL || capacity <= s.length) {
        return false;
    }
    for (i = 0u; i < s.length; ++i) {
        dst[i] = s.data[i];
    }
    dst[s.length] = '\0';
    return true;
}
