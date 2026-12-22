#ifndef SPACEYC_LEXER_KWTABLE_H
#define SPACEYC_LEXER_KWTABLE_H

#include "token.h"

/*
 * Keyword table shared by the lexer. Sorted by length then spelling
 * for a compact linear scan; keywords are token kinds, not
 * identifiers (design section 2.1).
 */
typedef struct {
    const char *spelling;
    uint16_t kind;
} SC_Keyword;

extern const SC_Keyword sc_keyword_table[];
extern const size_t sc_keyword_table_count;

#endif
