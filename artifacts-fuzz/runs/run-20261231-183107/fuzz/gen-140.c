#deOOOOOOOOOOOOOOOOfine LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # xt joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));b#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef W{IDE
#define WIDE(x) W x
int after_redefine;
#d
