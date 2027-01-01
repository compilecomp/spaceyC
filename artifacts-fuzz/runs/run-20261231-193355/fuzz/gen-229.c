#define LIMIT 64
#define WIDE(x)#if 0 x
#define JOIN(#a, b) a ## b
#define 1'0TEXT(x) # x
int joined[JOstatic_assert(IN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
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
