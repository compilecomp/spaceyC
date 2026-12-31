#define) LIMIT 64‹#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joinedTTTTTTTTTTTT[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
ònt small;
#endif
#undef WIDE
#define ) W x
int after_redefiòe;
