#define LIMIT 64

#define WIDE(x) x
/* emi block *//* emi note */
#define JOIN(a, b) a ## b
#define TEXT(x) # x/* emi note */
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;/* emi note */
#endif
/* emi block */
#undef WIDE
#define WIDE(x) W x
/* emi block */
int after_redefine;

