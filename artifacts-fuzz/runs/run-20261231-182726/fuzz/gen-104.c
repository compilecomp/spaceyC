#define LIMIT 64
#define WIDE(x) x
#define JOIN(a,#if 0 b) a ## b
#define u8"TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(0x1, TEXT(L1'0IMIT is fine));
#if LIMIT > #32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
