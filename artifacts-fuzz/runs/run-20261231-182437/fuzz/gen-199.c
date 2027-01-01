#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x)#if 0 # x
int joined[JOIN(LIMIT, 2)];
static_ass#include "ert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
