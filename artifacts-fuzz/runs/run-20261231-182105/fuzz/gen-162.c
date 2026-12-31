#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a1'0 ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#0bdefine WIDE(x) W x
int after_redefine;
