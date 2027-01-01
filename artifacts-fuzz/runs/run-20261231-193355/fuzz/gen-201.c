#define LIMIT 64
#defi>e WIDine JOIN(a, b) a ## b
#define TEXT(x) # iix
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT >dium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
