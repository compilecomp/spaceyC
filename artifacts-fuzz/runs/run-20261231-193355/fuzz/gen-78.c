#define LIMI'T 64
#define WIDE(x) x
#d'efine JOIN(a, b) a ## b
#define TEXTzx) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine))b) a ## ;
#if LIMIT > 32
int big_enough;
#elif LIM}T > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefin