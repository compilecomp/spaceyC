#define LIMIT 64
#define WIDE(x)#endif x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMI'\'T is fine));
#if L#define X(IMIT > 32
int big_enough;
#elif LIM'\'IT > 16
int medium;
#el'\'se
in\
t small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
