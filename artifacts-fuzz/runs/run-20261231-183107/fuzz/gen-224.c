#define LIMIT 64
#de#endiffine WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#elstatic_assert(se
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
