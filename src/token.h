#ifndef SPACEYC_TOKEN_H
#define SPACEYC_TOKEN_H

#include "scstd/base.h"

/*
 * Token kinds. C23 keywords are token kinds, not identifier strings
 * (design section 2.1). Values are grouped by class so range checks
 * are branch-cheap.
 */
typedef enum {
    /* 0..15: end, whitespace-class, error */
    SC_TOKEN_EOF = 0,
    SC_TOKEN_ERROR,

    /* 2..15: literals */
    SC_TOKEN_PP_NUMBER = 2, /* preprocessing number; lexer never types it */
    SC_TOKEN_CHAR_CONST,
    SC_TOKEN_STRING_CONST,

    /* 16..95: identifiers and keywords (58 keywords: 17..74) */
    SC_TOKEN_IDENTIFIER = 16,
    SC_TOKEN_KEYWORD_FIRST = 17,
    SC_TOKEN_KW_AUTO,
    SC_TOKEN_KW_BREAK,
    SC_TOKEN_KW_CASE,
    SC_TOKEN_KW_CHAR,
    SC_TOKEN_KW_CONST,
    SC_TOKEN_KW_CONTINUE,
    SC_TOKEN_KW_DEFAULT,
    SC_TOKEN_KW_DO,
    SC_TOKEN_KW_DOUBLE,
    SC_TOKEN_KW_ELSE,
    SC_TOKEN_KW_ENUM,
    SC_TOKEN_KW_EXTERN,
    SC_TOKEN_KW_FLOAT,
    SC_TOKEN_KW_FOR,
    SC_TOKEN_KW_GOTO,
    SC_TOKEN_KW_IF,
    SC_TOKEN_KW_INLINE,
    SC_TOKEN_KW_INT,
    SC_TOKEN_KW_LONG,
    SC_TOKEN_KW_REGISTER,
    SC_TOKEN_KW_RESTRICT,
    SC_TOKEN_KW_RETURN,
    SC_TOKEN_KW_SHORT,
    SC_TOKEN_KW_SIGNED,
    SC_TOKEN_KW_SIZEOF,
    SC_TOKEN_KW_STATIC,
    SC_TOKEN_KW_STRUCT,
    SC_TOKEN_KW_SWITCH,
    SC_TOKEN_KW_TYPEDEF,
    SC_TOKEN_KW_UNION,
    SC_TOKEN_KW_UNSIGNED,
    SC_TOKEN_KW_VOID,
    SC_TOKEN_KW_VOLATILE,
    SC_TOKEN_KW_WHILE,
    SC_TOKEN_KW__ALIGNAS,
    SC_TOKEN_KW__ALIGNOF,
    SC_TOKEN_KW__ATOMIC,
    SC_TOKEN_KW__BITINT,
    SC_TOKEN_KW__BOOL,
    SC_TOKEN_KW__COMPLEX,
    SC_TOKEN_KW__DECIMAL128,
    SC_TOKEN_KW__DECIMAL32,
    SC_TOKEN_KW__DECIMAL64,
    SC_TOKEN_KW__GENERIC,
    SC_TOKEN_KW__NORETURN,
    SC_TOKEN_KW__STATIC_ASSERT,
    SC_TOKEN_KW__THREAD_LOCAL,
    SC_TOKEN_KW_ALIGNAS,
    SC_TOKEN_KW_ALIGNOF,
    SC_TOKEN_KW_BOOL,
    SC_TOKEN_KW_CONSTEXPR,
    SC_TOKEN_KW_FALSE,
    SC_TOKEN_KW_NULLPTR,
    SC_TOKEN_KW_STATIC_ASSERT,
    SC_TOKEN_KW_THREAD_LOCAL,
    SC_TOKEN_KW_TRUE,
    SC_TOKEN_KW_TYPEOF,
    SC_TOKEN_KW_TYPEOF_UNQUAL,
    SC_TOKEN_KEYWORD_LAST = SC_TOKEN_KW_TYPEOF_UNQUAL,

    /* 48..95: unused reserved range */

    /* 96..159: punctuators */
    SC_TOKEN_PUNCT_FIRST = 96,
    SC_TOKEN_LBRACKET,
    SC_TOKEN_RBRACKET,
    SC_TOKEN_LPAREN,
    SC_TOKEN_RPAREN,
    SC_TOKEN_LBRACE,
    SC_TOKEN_RBRACE,
    SC_TOKEN_PERIOD,
    SC_TOKEN_ARROW,
    SC_TOKEN_PLUSPLUS,
    SC_TOKEN_MINUSMINUS,
    SC_TOKEN_AMP,
    SC_TOKEN_STAR,
    SC_TOKEN_PLUS,
    SC_TOKEN_MINUS,
    SC_TOKEN_TILDE,
    SC_TOKEN_BANG,
    SC_TOKEN_SLASH,
    SC_TOKEN_PERCENT,
    SC_TOKEN_LSHIFT,
    SC_TOKEN_RSHIFT,
    SC_TOKEN_LT,
    SC_TOKEN_GT,
    SC_TOKEN_LE,
    SC_TOKEN_GE,
    SC_TOKEN_EQ,
    SC_TOKEN_NE,
    SC_TOKEN_CARET,
    SC_TOKEN_PIPE,
    SC_TOKEN_ANDAND,
    SC_TOKEN_OROR,
    SC_TOKEN_QUESTION,
    SC_TOKEN_COLON,
    SC_TOKEN_SEMICOLON,
    SC_TOKEN_ELLIPSIS,
    SC_TOKEN_ASSIGN,
    SC_TOKEN_MULEQ,
    SC_TOKEN_DIVEQ,
    SC_TOKEN_MODEQ,
    SC_TOKEN_ADDEQ,
    SC_TOKEN_SUBEQ,
    SC_TOKEN_LSHIFTEQ,
    SC_TOKEN_RSHIFTEQ,
    SC_TOKEN_ANDEQ,
    SC_TOKEN_CARETEQ,
    SC_TOKEN_PIPEEQ,
    SC_TOKEN_COMMA,
    SC_TOKEN_HASH,
    SC_TOKEN_HASHHASH,
    SC_TOKEN_PUNCT_LAST = SC_TOKEN_HASHHASH
} SC_TokenKind;

/*
 * Compact token record (design section 3.3). Ordinary tokens
 * reference mapped source bytes by (file_id, offset, length) only
 * while the mapping is live.
 */
typedef struct {
    uint64_t offset;
    uint64_t value;
    uint32_t length;
    uint32_t file_id;
    uint16_t kind;
    uint16_t flags;
} SC_Token;

#define SC_TOKEN_FLAG_NONE       ((uint16_t)0u)
#define SC_TOKEN_FLAG_DIGRAPH    ((uint16_t)1u << 0) /* spelled with a digraph */
#define SC_TOKEN_FLAG_PREFIXED   ((uint16_t)1u << 1) /* u8/u/U/L literal prefix seen */
/*
 * Beginning of a logical line: at least one newline was crossed
 * since the previous token (or it is the first token of the file).
 * Backslash-newline splices do NOT confer this flag: phase 2 joins
 * the lines before directive recognition, so "# \ splice define"
 * is a directive on one logical line. The preprocessor uses BOL to
 * detect directives and the end of a directive's logical line.
 */
#define SC_TOKEN_FLAG_BOL        ((uint16_t)1u << 2)
/*
 * Whitespace (or a comment) preceded this token in its source line.
 * Set by the lexer; preserved through the macro engine's token
 * ownership copies. The stringize operator (#) uses it to spell the
 * C23 6.10.5.1p4 rule: each inter-token whitespace OCCURRENCE in the
 * raw argument becomes one blank space in the string, and no space
 * is INVENTED between tokens that were adjacent (the wave 4 fuzz
 * finding: spaceyc stringized "JOIN(7, 7)" as "JOIN ( 7 , 7 )",
 * disagreeing with GCC and Clang).
 */
#define SC_TOKEN_FLAG_HAD_WS     ((uint16_t)1u << 3)

/* Range predicates used by the parser and tests. */
bool sc_token_is_keyword(uint16_t kind);
bool sc_token_is_punctuator(uint16_t kind);

#endif
