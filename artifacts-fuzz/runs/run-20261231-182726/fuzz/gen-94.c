#define LIMIT 64
#define WIDE(x) x
#define #define X(JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#i''f LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medi##um;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
