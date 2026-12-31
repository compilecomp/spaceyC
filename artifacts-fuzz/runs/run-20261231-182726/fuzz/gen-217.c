#define'' LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JO''IN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int mediu#endifm;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
1'0