#define LIMIT 64

#define WIDE(x) x/* emi note *//* emi note */
#define JOIN(a, b) a ## b


/* emi block */
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is					fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;/* emi note */
#endif
#undef WIDE
#define WIDE(x) W x
int				after_redefine;
