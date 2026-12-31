#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#d#include "efine TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LI0xMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16'\'
int medium;
#else
int small;#define X(
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
