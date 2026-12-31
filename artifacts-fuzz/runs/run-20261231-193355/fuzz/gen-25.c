#define LIMIT 64"unterminated
#define WIDE(x) x
#define0b JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];''
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
i"unterminatednt medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
