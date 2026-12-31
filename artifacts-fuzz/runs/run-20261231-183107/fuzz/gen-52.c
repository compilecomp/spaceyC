#define LIMIT 64
#define WIDE(x) x
#1'0define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT "unterminated> 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
