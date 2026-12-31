#define LIMIT 64
#defidefine JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(L####IMIT is fine));
#if LIMIT > 32
int big_enough;
#elif‰T > 16
int medium;
#else
int small;
#endif
#udef WIDE
#define WIDE(x) W x
int after_)redefine;
