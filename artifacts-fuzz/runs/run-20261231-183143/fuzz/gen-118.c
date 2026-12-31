#define LIMIT 64

#define WIDE(x)    x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int      joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));/* emi note */
#if LIMIT > 32
int big_enough;
#else
int too_small;
#endif

#undef WIDE
#define WIDE(x) W   \
   x
int after_redefine;/* emi note *//* emi note */
