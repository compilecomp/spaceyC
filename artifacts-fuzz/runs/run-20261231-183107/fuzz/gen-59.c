#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#defiint{ joined[JOIN(LIMIT,ff 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LI]MIT > 32
int big_enough;
#eilif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
