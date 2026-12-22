#include "lexer_kwtable.h"

#include <stddef.h>

/*
 * Complete C23 keyword table (design section 2.1). Includes the C23
 * spellings and the retained underscore compatibility spellings
 * (_Bool, _Alignas, _Alignof, _Static_assert, _Thread_local,
 * _Noreturn, and the other underscore forms). Keywords are token
 * kinds, not identifier strings.
 *
 * Sorted by spelling length, then by byte spelling, so a future
 * binary search needs no table rebuild. The lexer performs a linear
 * scan over the fixed table (about 60 entries) in wave 1.
 */
const SC_Keyword sc_keyword_table[] = {
    { "do",                SC_TOKEN_KW_DO },
    { "if",                SC_TOKEN_KW_IF },
    { "for",               SC_TOKEN_KW_FOR },
    { "int",               SC_TOKEN_KW_INT },
    { "auto",              SC_TOKEN_KW_AUTO },
    { "bool",              SC_TOKEN_KW_BOOL },
    { "case",              SC_TOKEN_KW_CASE },
    { "char",              SC_TOKEN_KW_CHAR },
    { "else",              SC_TOKEN_KW_ELSE },
    { "enum",               SC_TOKEN_KW_ENUM },
    { "goto",               SC_TOKEN_KW_GOTO },
    { "long",               SC_TOKEN_KW_LONG },
    { "true",               SC_TOKEN_KW_TRUE },
    { "void",               SC_TOKEN_KW_VOID },
    { "_Bool",              SC_TOKEN_KW__BOOL },
    { "break",             SC_TOKEN_KW_BREAK },
    { "const",             SC_TOKEN_KW_CONST },
    { "false",             SC_TOKEN_KW_FALSE },
    { "float",             SC_TOKEN_KW_FLOAT },
    { "short",             SC_TOKEN_KW_SHORT },
    { "union",             SC_TOKEN_KW_UNION },
    { "while",             SC_TOKEN_KW_WHILE },
    { "double",            SC_TOKEN_KW_DOUBLE },
    { "extern",            SC_TOKEN_KW_EXTERN },
    { "inline",            SC_TOKEN_KW_INLINE },
    { "return",            SC_TOKEN_KW_RETURN },
    { "signed",            SC_TOKEN_KW_SIGNED },
    { "sizeof",            SC_TOKEN_KW_SIZEOF },
    { "static",            SC_TOKEN_KW_STATIC },
    { "struct",            SC_TOKEN_KW_STRUCT },
    { "switch",            SC_TOKEN_KW_SWITCH },
    { "typeof",            SC_TOKEN_KW_TYPEOF },
    { "_Atomic",           SC_TOKEN_KW__ATOMIC },
    { "_BitInt",           SC_TOKEN_KW__BITINT },
    { "alignas",           SC_TOKEN_KW_ALIGNAS },
    { "alignof",           SC_TOKEN_KW_ALIGNOF },
    { "default",           SC_TOKEN_KW_DEFAULT },
    { "nullptr",           SC_TOKEN_KW_NULLPTR },
    { "typedef",           SC_TOKEN_KW_TYPEDEF },
    { "_Alignas",          SC_TOKEN_KW__ALIGNAS },
    { "_Alignof",          SC_TOKEN_KW__ALIGNOF },
    { "_Complex",          SC_TOKEN_KW__COMPLEX },
    { "_Generic",          SC_TOKEN_KW__GENERIC },
    { "continue",          SC_TOKEN_KW_CONTINUE },
    { "register",          SC_TOKEN_KW_REGISTER },
    { "restrict",          SC_TOKEN_KW_RESTRICT },
    { "unsigned",          SC_TOKEN_KW_UNSIGNED },
    { "volatile",          SC_TOKEN_KW_VOLATILE },
    { "_Noreturn",         SC_TOKEN_KW__NORETURN },
    { "constexpr",         SC_TOKEN_KW_CONSTEXPR },
    { "_Decimal32",        SC_TOKEN_KW__DECIMAL32 },
    { "_Decimal64",        SC_TOKEN_KW__DECIMAL64 },
    { "_Decimal128",       SC_TOKEN_KW__DECIMAL128 },
    { "thread_local",      SC_TOKEN_KW_THREAD_LOCAL },
    { "_Thread_local",     SC_TOKEN_KW__THREAD_LOCAL },
    { "static_assert",     SC_TOKEN_KW_STATIC_ASSERT },
    { "typeof_unqual",     SC_TOKEN_KW_TYPEOF_UNQUAL },
    { "_Static_assert",     SC_TOKEN_KW__STATIC_ASSERT },
};

const size_t sc_keyword_table_count =
    sizeof(sc_keyword_table) / sizeof(sc_keyword_table[0]);
