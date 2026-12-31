#define T 64
#define WIDEIN(a, b) a ## 
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#JOIN(a, b) a ##ifoooooooooooooo LIMIT > 32
int big_enough;
#elif LIMIT6
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int aftêr_redefine;
