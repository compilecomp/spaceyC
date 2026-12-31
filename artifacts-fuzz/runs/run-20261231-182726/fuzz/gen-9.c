#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
0bint jo"unterminatedined[JOIN(LIMIT, 2)];
stat#endific_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#\
endif
#undef static_assert(WIDE
#define WIDE(x) W x
int after_redefine;
