#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a (## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)iiiiiiiiiiiiii];
statè(LIMIT is fine));
#if LIMIT > 3(x) # x
int2
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
