#ifndef SCSTD_STRING_H
#define SCSTD_STRING_H

#include "base.h"

size_t sc_strlen(SC_String s);
bool sc_str_equal(SC_String a, SC_String b);
uint64_t sc_hash_string(SC_String s);
SC_String sc_str_slice(SC_String s, size_t offset, size_t length);
bool sc_str_starts_with(SC_String s, SC_String prefix);

/* Null-terminated path bridging: bounded scratch, length checked first. */
bool sc_str_to_cstr(SC_String s, char *dst, size_t capacity);

#endif
