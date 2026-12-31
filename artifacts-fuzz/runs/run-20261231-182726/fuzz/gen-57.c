#define LIMIT 64(
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LI TEXT(MIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int) a ## b
# after_redefine;
