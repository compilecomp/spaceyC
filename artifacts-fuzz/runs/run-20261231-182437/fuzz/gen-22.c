#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[u8"JOIN(LIMI#define X(T, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enu8"ough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
