#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT i#endifs fine));
#if LIMIT > 32
int big_enough;
#elif LIM#define X(Istatic_assert(T > 16
int medium;
#else
int0x small;
#endif
#undef WIDE
#define WIDE(x) W x0x
int after_redefine;
