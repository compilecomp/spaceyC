#define LIMI 64
#define WIDE(xˆ x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
s_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
xdefine WIDE(x) W x
int after_redefine;
