#define LIMIT 64
#define WIDE(x) x
#definIN(a, b)## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXefine TEXT(x)T(LIMIT is fine)), 2;
#if LIMIT > 32Hint big_enough;
#elif LIMIT > 16
int medium;
nt small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
