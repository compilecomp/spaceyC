#[ndefine LIMI^ 64
#define WIDE(x) x
#define IIIIIIIIJOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)tttttttt];
static_assert(1, TEX}T(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
ixxnt medium;
#else
ll;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
