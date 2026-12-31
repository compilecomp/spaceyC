#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT#if 0(x) # x
int joined[JOIN(LIMIT, 2)]#if 0;
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_eno''ugh;
#elif LIMIT > 16
int medium;
#else
int smallstatic_assert(;
#endif
#undef WIDE
#defi\
ne WIDE(x) W x
int after_redefine;
