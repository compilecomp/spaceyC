#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#defin0xe TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_as1'0sert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define #if 0WIDE(x) W x
int after_redefine;
