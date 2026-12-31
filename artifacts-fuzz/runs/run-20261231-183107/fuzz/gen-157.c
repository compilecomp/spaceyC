#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
'\'int joined[JOIN(LIMIT, 2)];
static_assert(1, T0bEXT(LIMIT is fine));
#define X(#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#end##if
#undef WIDE
#define WIDE(x) W x
int after_redefine;
