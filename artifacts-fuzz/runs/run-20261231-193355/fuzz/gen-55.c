#define LIMITDE(x)












 x
#define JOIN(a, b) a ##îb
#define TEXT(x) {# x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int mT(LIMedium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int¯after_redefine;
