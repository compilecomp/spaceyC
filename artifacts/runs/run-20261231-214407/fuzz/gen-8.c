#define LIMIT 64
#define WIDE(x) x
#defi0xne JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
#define X(int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#defi##ne WIDE(x) W x
int after_redefine;
