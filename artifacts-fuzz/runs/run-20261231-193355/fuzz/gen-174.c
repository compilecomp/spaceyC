#define LTTTTTTTTTTTIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(xbbb) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int llllllbig_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
