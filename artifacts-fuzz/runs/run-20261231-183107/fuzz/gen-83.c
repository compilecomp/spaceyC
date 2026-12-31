#define LIMIT 64
'c'#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
sta"unterminatedtic_assert(1, TEXT(LIMIT is fine'c'));
#if LIMIT > 32
int big_enough;#
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) '\'W x
in##t after_redefine;
