/*
 * testing/corpus/tags.c — tag list helpers
 * (c23-compiler-testing-architecture.md section 7).
 *
 * A manifest's `tags` value is a comma separated list stored as one
 * raw string ("pp,macro"). These helpers answer membership and count
 * questions without allocating: both walk the list in place and trim
 * ASCII space and tab around every element, because the manifest
 * grammar trims only the whole value, not the list elements.
 *
 * Empty elements (",,a", " , ") are not tags: ct_tags_count skips
 * them and ct_tags_contains never matches one. A NULL or empty list
 * contains nothing. The `tag` argument is trimmed with the same rule
 * so "macro" matches the element " macro ".
 *
 * No heap, no stdio, no OS headers; <string.h> is not included
 * because -Iscstd shadows it (same convention as
 * testing/compiler/flags.c), so the byte helpers are local.
 */

#include "testing/include/manifest.h"

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static bool tags_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static size_t tags_cstr_len(const char *s)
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

/*
 * Computes the trimmed span of one list element: *begin advances past
 * leading blanks, *end retreats before trailing blanks. The span is
 * empty when the element holds nothing but blanks.
 */
static void tags_element_span(const char *list,
                              size_t *begin, size_t *end)
{
    size_t first = *begin;
    size_t last = *end; /* exclusive, and always first <= last here */

    while (first < last && tags_is_space(list[first])) {
        ++first;
    }
    while (last > first && tags_is_space(list[last - 1u])) {
        --last;
    }
    *begin = first;
    *end = last;
}

/* ------------------------------------------------------------------ */
/* Public helpers (declared here; consumers declare them locally       */
/* because the frozen headers own the public surface)                  */
/* ------------------------------------------------------------------ */

bool ct_tags_contains(const char *tags, const char *tag);
size_t ct_tags_count(const char *tags);

/*
 * Returns true when `tag` (trimmed) equals one element (trimmed) of
 * the comma separated `tags` list. NULL or empty inputs on either
 * side never match; an empty tag argument never matches.
 */
bool ct_tags_contains(const char *tags, const char *tag)
{
    size_t list_len;
    size_t tag_len;
    size_t tag_first = 0u;
    size_t tag_last;
    size_t cursor = 0u;

    if (tags == NULL || tag == NULL) {
        return false;
    }
    list_len = tags_cstr_len(tags);
    tag_last = tags_cstr_len(tag);
    tags_element_span(tag, &tag_first, &tag_last);
    if (tag_first == tag_last) {
        return false; /* an empty tag is not a member of anything */
    }
    tag_len = tag_last - tag_first;

    while (cursor <= list_len) {
        size_t begin = cursor;
        size_t end = cursor;

        while (end < list_len && tags[end] != ',') {
            ++end;
        }
        tags_element_span(tags, &begin, &end);
        if (end - begin == tag_len) {
            size_t i = 0u;
            bool equal = true;

            while (i < tag_len) {
                if (tags[begin + i] != tag[tag_first + i]) {
                    equal = false;
                    break;
                }
                ++i;
            }
            if (equal) {
                return true;
            }
        }
        if (end >= list_len) {
            break;
        }
        cursor = end + 1u; /* past the separator */
    }
    return false;
}

/*
 * Number of non-empty (after trimming) elements in the comma
 * separated `tags` list; NULL or an empty string counts zero.
 */
size_t ct_tags_count(const char *tags)
{
    size_t list_len;
    size_t cursor = 0u;
    size_t count = 0u;

    if (tags == NULL) {
        return 0u;
    }
    list_len = tags_cstr_len(tags);
    while (cursor <= list_len) {
        size_t begin = cursor;
        size_t end = cursor;

        while (end < list_len && tags[end] != ',') {
            ++end;
        }
        tags_element_span(tags, &begin, &end);
        if (begin != end) {
            ++count;
        }
        if (end >= list_len) {
            break;
        }
        cursor = end + 1u;
    }
    return count;
}
