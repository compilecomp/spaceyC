#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[static_assert(JOIN(LIMIT,'\' 2)];
static_assert(1, TEXT(LIMIT is fine));
0x#i#include "f LIMIT > 32
int big_enough;
0b#elif LIMIT > 16
int medium;#if 0
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
